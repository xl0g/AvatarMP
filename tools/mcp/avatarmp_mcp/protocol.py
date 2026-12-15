"""A minimal MCP server over stdio: newline-delimited JSON-RPC 2.0 (no SDK needed).

Implements initialize, ping, tools/list, tools/call, resources/list and resources/read. Each
tools/call runs on its own thread so a long build does not block status queries; replies are
written whole under a lock.
"""

import json
import sys
import threading
import traceback

SUPPORTED_VERSIONS = ("2025-06-18", "2025-03-26", "2024-11-05")


class ToolError(Exception):
    """A refusal or failure reported to the client as a tool result with isError."""

    def __init__(self, message, **details):
        super().__init__(message)
        self.details = details


class Server:
    def __init__(self, name, version, tools, resources=None, instructions=None):
        # tools: {name: (description, input_schema, handler(args) -> dict)}
        # resources: object with list() -> [dict] and read(uri) -> (mime, text)
        self.name = name
        self.version = version
        self.tools = tools
        self.resources = resources
        self.instructions = instructions
        self._out_lock = threading.Lock()

    def _send(self, message):
        data = json.dumps(message, ensure_ascii=False, separators=(",", ":"))
        with self._out_lock:
            sys.stdout.write(data + "\n")
            sys.stdout.flush()

    def _reply(self, rid, result=None, error=None):
        message = {"jsonrpc": "2.0", "id": rid}
        if error is not None:
            message["error"] = error
        else:
            message["result"] = result
        self._send(message)

    def _initialize(self, params):
        asked = (params or {}).get("protocolVersion")
        version = asked if asked in SUPPORTED_VERSIONS else SUPPORTED_VERSIONS[0]
        capabilities = {"tools": {"listChanged": False}}
        if self.resources:
            capabilities["resources"] = {"listChanged": False, "subscribe": False}
        result = {
            "protocolVersion": version,
            "capabilities": capabilities,
            "serverInfo": {"name": self.name, "version": self.version},
        }
        if self.instructions:
            result["instructions"] = self.instructions
        return result

    def _call_tool(self, rid, params):
        name = params.get("name")
        args = params.get("arguments") or {}
        if name not in self.tools:
            self._reply(rid, error={"code": -32602, "message": f"unknown tool {name!r}"})
            return
        handler = self.tools[name][2]
        try:
            result = handler(args)
            is_error = False
        except ToolError as e:
            result = {"error": str(e), **e.details}
            is_error = True
        except Exception as e:  # a bug of ours: reported, never fatal
            result = {"error": f"{type(e).__name__}: {e}", "traceback": traceback.format_exc(limit=6)}
            is_error = True
        text = json.dumps(result, ensure_ascii=False, indent=1)
        self._reply(rid, {"content": [{"type": "text", "text": text}], "structuredContent": result, "isError": is_error})

    def _handle(self, message):
        method = message.get("method")
        rid = message.get("id")
        params = message.get("params") or {}
        if rid is None:  # notifications (initialized, cancelled): nothing to answer
            return
        try:
            if method == "initialize":
                self._reply(rid, self._initialize(params))
            elif method == "ping":
                self._reply(rid, {})
            elif method == "tools/list":
                tools = [{"name": n, "description": d, "inputSchema": s} for n, (d, s, _) in self.tools.items()]
                self._reply(rid, {"tools": tools})
            elif method == "tools/call":
                threading.Thread(target=self._call_tool, args=(rid, params), daemon=True).start()
            elif method == "resources/list" and self.resources:
                self._reply(rid, {"resources": self.resources.list()})
            elif method == "resources/templates/list":
                self._reply(rid, {"resourceTemplates": []})
            elif method == "resources/read" and self.resources:
                uri = params.get("uri", "")
                found = self.resources.read(uri)
                if found is None:
                    self._reply(rid, error={"code": -32002, "message": f"resource not found: {uri}"})
                else:
                    mime, text = found
                    self._reply(rid, {"contents": [{"uri": uri, "mimeType": mime, "text": text}]})
            elif method == "prompts/list":
                self._reply(rid, {"prompts": []})
            else:
                self._reply(rid, error={"code": -32601, "message": f"method not found: {method}"})
        except Exception as e:
            self._reply(rid, error={"code": -32603, "message": f"{type(e).__name__}: {e}"})

    def serve(self):
        for raw in sys.stdin:
            raw = raw.strip()
            if not raw:
                continue
            try:
                message = json.loads(raw)
            except json.JSONDecodeError as e:
                self._send({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": f"parse error: {e}"}})
                continue
            for item in message if isinstance(message, list) else [message]:
                if isinstance(item, dict):
                    self._handle(item)

#include <utils/safe_win32.h>

#include "script_calls.h"

#include "appearance.h"
#include "asset_override.h"
#include "paint_pose.h"
#include "warpaint.h"

#include "core/project_path.h"
#include "core/trace.h"

#include <nlohmann/json.hpp>

#include <wincodec.h>

#include <cstdio>
#include <cstring>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        bool FromBase64(const std::string &in, std::vector<uint8_t> &out) {
            static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            int8_t value[256];
            std::memset(value, -1, sizeof(value));
            for (int i = 0; i < 64; ++i) {
                value[static_cast<uint8_t>(kAlphabet[i])] = static_cast<int8_t>(i);
            }
            // A data URL's prefix skipped.
            const size_t from = in.rfind("base64,") != std::string::npos ? in.rfind("base64,") + 7 : 0;
            uint32_t bits = 0;
            int count     = 0;
            out.clear();
            out.reserve(in.size() * 3 / 4);
            for (size_t i = from; i < in.size(); ++i) {
                const char c = in[i];
                if (c == '=' || c == '\n' || c == '\r' || c == ' ') {
                    continue;
                }
                const int8_t v = value[static_cast<uint8_t>(c)];
                if (v < 0) {
                    return false;
                }
                bits = (bits << 6) | static_cast<uint32_t>(v);
                count += 6;
                if (count >= 8) {
                    count -= 8;
                    out.push_back(static_cast<uint8_t>(bits >> count));
                }
            }
            return !out.empty();
        }

        std::string ToBase64(const std::vector<uint8_t> &in) {
            static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            out.reserve((in.size() + 2) / 3 * 4);
            for (size_t i = 0; i < in.size(); i += 3) {
                const uint32_t n = (in[i] << 16) | (i + 1 < in.size() ? in[i + 1] << 8 : 0) | (i + 2 < in.size() ? in[i + 2] : 0);
                out += kAlphabet[(n >> 18) & 63];
                out += kAlphabet[(n >> 12) & 63];
                out += i + 1 < in.size() ? kAlphabet[(n >> 6) & 63] : '=';
                out += i + 2 < in.size() ? kAlphabet[n & 63] : '=';
            }
            return out;
        }

        // A character mesh of the game's (.mmb under characterart/), read by its own loader, in base64: the paint page
        // reads its geometry itself. Nothing of the game's leaves this machine.
        std::string PaintModel(const std::string &path) {
            if (path.rfind("blue/baked/characterart/", 0) != 0 || path.size() < 5 || path.compare(path.size() - 4, 4, ".mmb") != 0 || path.find("..") != std::string::npos) {
                return "error: a characterart .mmb path";
            }
            CreateDirectoryA((Core::gProjectPath + "\\paint").c_str(), nullptr);
            const std::string file = Core::gProjectPath + "\\paint\\model.mmb";
            size_t size            = 0;
            if (!SaveGameFile(path, file, &size) || !size) {
                return "error: not read";
            }
            FILE *in = std::fopen(file.c_str(), "rb");
            if (!in) {
                return "error: not opened";
            }
            std::vector<uint8_t> data(size);
            const size_t got = std::fread(data.data(), 1, size, in);
            std::fclose(in);
            std::remove(file.c_str());
            if (got != size) {
                return "error: short read";
            }
            return ToBase64(data);
        }

        // A PNG's R and G (WIC), side² texels of 2 bytes; square, a power of two up to 1024.
        bool DecodePng(const std::vector<uint8_t> &png, std::vector<uint8_t> &rg, int *side, std::string *error) {
            const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            IWICImagingFactory *factory = nullptr;
            IWICStream *stream          = nullptr;
            IWICBitmapDecoder *decoder  = nullptr;
            IWICBitmapFrameDecode *frame = nullptr;
            IWICFormatConverter *convert = nullptr;
            bool ok                      = false;
            UINT w = 0, h = 0;
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
                *error = "WIC unavailable";
            }
            else if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(const_cast<BYTE *>(png.data()), static_cast<DWORD>(png.size())))
                     || FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) || FAILED(decoder->GetFrame(0, &frame))
                     || FAILED(frame->GetSize(&w, &h))) {
                *error = "not an image";
            }
            else if (w != h || w < 4 || w > 1024 || (w & (w - 1))) {
                *error = "the image must be square, a power of two from 4 to 1024";
            }
            else if (FAILED(factory->CreateFormatConverter(&convert))
                     || FAILED(convert->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                *error = "image not converted";
            }
            else {
                std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
                if (FAILED(convert->CopyPixels(nullptr, w * 4, static_cast<UINT>(rgba.size()), rgba.data()))) {
                    *error = "image not read";
                }
                else {
                    rg.resize(static_cast<size_t>(w) * h * 2);
                    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
                        rg[i * 2]     = rgba[i * 4];
                        rg[i * 2 + 1] = rgba[i * 4 + 1];
                    }
                    *side = static_cast<int>(w);
                    ok    = true;
                }
            }
            for (IUnknown *object : {static_cast<IUnknown *>(convert), static_cast<IUnknown *>(frame), static_cast<IUnknown *>(decoder), static_cast<IUnknown *>(stream),
                                     static_cast<IUnknown *>(factory)}) {
                if (object) {
                    object->Release();
                }
            }
            if (SUCCEEDED(init)) {
                CoUninitialize();
            }
            return ok;
        }

        bool GuidOf(const std::string &name, uint8_t *guid) {
            for (const auto &item : GetCatalog()) {
                if (item.name == name) {
                    std::memcpy(guid, item.guid, 16);
                    return true;
                }
            }
            return false;
        }

        // ["C_head", ...] -> [15, ...] (-1: not in our skeleton).
        std::string PaintBones(const std::string &arg) {
            const auto in = nlohmann::json::parse(arg, nullptr, false);
            if (!in.is_array()) {
                return "error: expected an array of bone names";
            }
            std::vector<std::string> names;
            for (const auto &name : in) {
                names.push_back(name.is_string() ? name.get<std::string>() : std::string());
            }
            return nlohmann::json(PaintBoneIndices(names)).dump();
        }

        // [15, ...] -> "view(16),projection(16),bone matrices(16 each)" as comma separated floats, world space.
        std::string PaintPoseCall(const std::string &arg) {
            const auto in = nlohmann::json::parse(arg, nullptr, false);
            if (!in.is_array()) {
                return "error: expected an array of bone indices";
            }
            std::vector<int> bones;
            for (const auto &bone : in) {
                bones.push_back(bone.is_number_integer() ? bone.get<int>() : -1);
            }
            std::vector<float> pose;
            if (!PaintPose(bones, pose)) {
                return "error: no pose yet";
            }
            std::string out;
            out.reserve(pose.size() * 10);
            char number[32];
            for (size_t i = 0; i < pose.size(); ++i) {
                std::snprintf(number, sizeof(number), i ? ",%.6g" : "%.6g", pose[i]);
                out += number;
            }
            return out;
        }

        std::string PaintSet(const std::string &arg) {
            const auto in = nlohmann::json::parse(arg, nullptr, false);
            if (!in.is_object() || !in.contains("item") || !in["item"].is_string()) {
                return "error: expected {item, part, png}";
            }
            uint8_t guid[16];
            if (!GuidOf(in["item"].get<std::string>(), guid)) {
                return "error: unknown item";
            }
            const std::string part = in.value("part", std::string("body"));
            const PaintPart which  = part == "head" ? PaintPart::Head : part == "arms" ? PaintPart::Arms : PaintPart::Body;
            std::vector<uint8_t> rg;
            int side = 0;
            std::string error;
            const bool live = in.value("live", false);
            LARGE_INTEGER t0, t1, t2, hz;
            QueryPerformanceCounter(&t0);
            if (in.contains("png") && in["png"].is_string()) {
                std::vector<uint8_t> png;
                if (!FromBase64(in["png"].get<std::string>(), png)) {
                    return "error: bad base64";
                }
                if (!DecodePng(png, rg, &side, &error)) {
                    return "error: " + error;
                }
            }
            QueryPerformanceCounter(&t1);
            const bool set = SetItemPaint(guid, which, rg, side, &error, live);
            QueryPerformanceCounter(&t2);
            QueryPerformanceFrequency(&hz);
            static uint32_t count = 0;
            if (live && count++ % 10 == 0) {
                Core::Trace("paint.set: %s %d², png %zu chars: decode %.1f ms, encode and write %.1f ms", part.c_str(), side, in.contains("png") && in["png"].is_string() ? in["png"].get_ref<const std::string &>().size() : 0,
                    (t1.QuadPart - t0.QuadPart) * 1000.0 / hz.QuadPart, (t2.QuadPart - t1.QuadPart) * 1000.0 / hz.QuadPart);
            }
            if (!set) {
                return "error: " + error;
            }
            return "ok";
        }
    } // namespace

    std::string ScriptCall(const std::string &name, const std::string &arg) {
        try {
            if (name == "paint.set") {
                return PaintSet(arg);
            }
            if (name == "paint.freeze") {
                SetPaintFreeze(arg == "1" || arg == "true");
                return "ok";
            }
            if (name == "paint.bones") {
                return PaintBones(arg);
            }
            if (name == "paint.pose") {
                return PaintPoseCall(arg);
            }
            if (name == "paint.model") {
                return PaintModel(arg);
            }
            return "error: unknown call " + name;
        }
        catch (const std::exception &e) {
            return std::string("error: ") + e.what();
        }
    }
} // namespace AvatarMP::Game

// ShaderDisasm <file>...: each game shader (.mbytecode: a Snowdrop header, then a DXBC container) disassembled
// to <file>.asm with the d3dcompiler_47.dll found next to this program (the game ships one).
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct Blob {
    virtual HRESULT __stdcall QueryInterface(const IID &, void **) = 0;
    virtual ULONG __stdcall AddRef()                               = 0;
    virtual ULONG __stdcall Release()                              = 0;
    virtual void *__stdcall GetBufferPointer()                     = 0;
    virtual SIZE_T __stdcall GetBufferSize()                       = 0;
};
using Disassemble_t = HRESULT(WINAPI *)(const void *, SIZE_T, UINT, const char *, Blob **);

int main(int argc, char **argv) {
    HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
    const auto disassemble = compiler ? reinterpret_cast<Disassemble_t>(GetProcAddress(compiler, "D3DDisassemble")) : nullptr;
    if (!disassemble) {
        std::fprintf(stderr, "no d3dcompiler_47.dll\n");
        return 1;
    }
    int done = 0;
    for (int i = 1; i < argc; ++i) {
        FILE *in = std::fopen(argv[i], "rb");
        if (!in) {
            continue;
        }
        std::vector<char> data;
        char chunk[65536];
        size_t n;
        while ((n = std::fread(chunk, 1, sizeof(chunk), in)) > 0) {
            data.insert(data.end(), chunk, chunk + n);
        }
        std::fclose(in);
        size_t at = 0;
        while (at + 4 <= data.size() && std::memcmp(&data[at], "DXBC", 4) != 0) {
            ++at;
        }
        if (at + 32 > data.size()) {
            std::fprintf(stderr, "%s: no DXBC\n", argv[i]);
            continue;
        }
        Blob *text = nullptr;
        const HRESULT hr = disassemble(&data[at], data.size() - at, 0, nullptr, &text);
        if (FAILED(hr) || !text) {
            std::fprintf(stderr, "%s: %08lx\n", argv[i], static_cast<unsigned long>(hr));
            continue;
        }
        std::string out = std::string(argv[i]) + ".asm";
        if (FILE *f = std::fopen(out.c_str(), "wb")) {
            std::fwrite(text->GetBufferPointer(), 1, text->GetBufferSize() ? text->GetBufferSize() - 1 : 0, f);
            std::fclose(f);
            ++done;
        }
        text->Release();
    }
    std::printf("%d disassembled\n", done);
    return 0;
}

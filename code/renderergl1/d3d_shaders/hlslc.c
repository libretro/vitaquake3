/* Compiles one HLSL entry point to bytecode with D3DCompile from the
 * d3dcompiler DLL named, for compile.sh (built for Windows, run under Wine
 * on other hosts):
 *   hlslc <d3dcompiler.dll> <file.hlsl> <entry> <target> <out> [NAME=VALUE...] */
#define COBJMACROS
#include <windows.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
	pD3DCompile compile;
	D3D_SHADER_MACRO defines[9];
	ID3DBlob *code = NULL, *errors = NULL;
	HMODULE dll;
	FILE *f;
	char *src;
	long len;
	int i, n = 0;
	HRESULT hr;

	if (argc < 6) {
		fprintf(stderr, "usage: hlslc <d3dcompiler.dll> <file.hlsl> <entry> <target> <out> [NAME=VALUE...]\n");
		return 2;
	}
	if (!(dll = LoadLibraryA(argv[1])) || !(compile = (pD3DCompile)(void *)GetProcAddress(dll, "D3DCompile"))) {
		fprintf(stderr, "no D3DCompile in %s\n", argv[1]);
		return 1;
	}
	if (!(f = fopen(argv[2], "rb")))
		return 1;
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	src = malloc((size_t)len + 1);
	fread(src, 1, (size_t)len, f);
	fclose(f);
	for (i = 6; i < argc && n < 8; i++, n++) {
		char *eq = strchr(argv[i], '=');
		if (eq)
			*eq = 0;
		defines[n].Name = argv[i];
		defines[n].Definition = eq ? eq + 1 : "1";
	}
	defines[n].Name = defines[n].Definition = NULL;
	hr = compile(src, (SIZE_T)len, argv[2], defines, NULL, argv[3], argv[4],
		D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
	if (errors)
		fprintf(stderr, "%.*s", (int)ID3D10Blob_GetBufferSize(errors), (const char *)ID3D10Blob_GetBufferPointer(errors));
	if (FAILED(hr) || !code)
		return 1;
	if (!(f = fopen(argv[5], "wb")))
		return 1;
	fwrite(ID3D10Blob_GetBufferPointer(code), 1, ID3D10Blob_GetBufferSize(code), f);
	fclose(f);
	return 0;
}

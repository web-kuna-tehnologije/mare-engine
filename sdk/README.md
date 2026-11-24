# Native SDK

The C API is declared in `include/mare/mare.h` and built as `mare_sdk`. The
`mare_c_sample` and `mare_standalone` targets demonstrate C and C++ usage.
The API currently supports one active engine at a time; the 2D module is a C++
API and is not exposed through the C SDK.

The .NET wrapper in `dotnet/` requires a separately built shared SDK library;
the default CMake target currently produces a static library.

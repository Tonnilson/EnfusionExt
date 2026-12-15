#pragma once

// The executable image of the host process: pe::module on Windows, elf::module on Linux.
// Both offer get_module(), handle(), rva_to<T>(), segments() and code_bytes().

#ifdef _WIN32
#include <pe/module.h>
namespace image = pe;
#else
#include <elf/module.h>
namespace image = elf;
#endif

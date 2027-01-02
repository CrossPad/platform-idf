// SPDX-License-Identifier: GPL-3.0-or-later
/* operator new (std::nothrow) for a firmware without C++ exceptions.
 *
 * libstdc++'s calls the throwing one and catches what it throws. With
 * CONFIG_COMPILER_CXX_EXCEPTIONS off ESP-IDF makes that throw an abort(), so
 * every `new (std::nothrow)` that finds no memory would restart the board in
 * place of giving nullptr. These ask the heap and give what it says. The
 * component's -u pulls them in before libstdc++'s. */
#include <sdkconfig.h>

#if !CONFIG_COMPILER_CXX_EXCEPTIONS
#include <cstdlib>
#include <new>

void* operator new(std::size_t size, const std::nothrow_t&) noexcept { return std::malloc(size ? size : 1); }

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept { return std::malloc(size ? size : 1); }

void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept
{
    return ::aligned_alloc(static_cast<std::size_t>(align), size ? size : 1);
}

void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept
{
    return ::aligned_alloc(static_cast<std::size_t>(align), size ? size : 1);
}
#endif

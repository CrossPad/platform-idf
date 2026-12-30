// Force-included by CMakeLists.txt when the host tests are built with MSVC,
// which has no __attribute__. The sources under test use it only for compiler
// diagnostics (printf format checks, deprecation), so it can go away there.
#pragma once
#define __attribute__(x)

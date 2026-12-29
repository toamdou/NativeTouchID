/* memset_s shim for CLT clang builds (Xcode builds get it from the SDK's
 * default feature set; plain clang -std=c++17 hides it). */
#ifndef NTID_COMPAT_MEMSET_S_H
#define NTID_COMPAT_MEMSET_S_H
#include <string.h>
#ifndef memset_s
#define memset_s(dest, destsz, ch, count) (memset((dest), (ch), (count)), 0)
#endif
#endif

#include "port_varargs.h"

namespace {
bool IsFlag(char c) { return c == '-' || c == '+' || c == ' ' || c == '#' || c == '0'; }
bool IsDigit(char c) { return c >= '0' && c <= '9'; }
}  // namespace

s32 PortPackFormatArgs(const char* fmt, PortVaList* va, u64* slots, s32 maxSlots)
{
    s32 n = 0;
    auto put = [&](u64 v) {
        if (n >= maxSlots) __builtin_trap();
        slots[n++] = v;
    };
    for (const char* p = fmt; *p; ++p) {
        if (*p != '%') continue;
        ++p;
        while (IsFlag(*p)) ++p;
        if (*p == '*') { put(PortSlotInt(PORT_VA_ARG(*va, s32))); ++p; }
        else while (IsDigit(*p) || *p == '-') ++p;
        if (*p == '.') {
            ++p;
            if (*p == '*') { put(PortSlotInt(PORT_VA_ARG(*va, s32))); ++p; }
            else while (IsDigit(*p) || *p == '-') ++p;
        }
        bool isLong = false, isVector = false;
        switch (*p) {
        case 'h': ++p; break;
        case 'l': ++p; if (*p == 'l') ++p; isLong = true; break;
        case 'L': case 'q': ++p; isLong = true; break;
        case 'v': case 'V': case 'm': case 'M': ++p; isVector = true; break;
        default: break;
        }
        switch (*p) {
        case '%': break;
        case 's': case 'n': case 'p': put(PortSlotPtr(PORT_VA_ARG(*va, void*))); break;
        case 'c': put(PortSlotInt(PORT_VA_ARG(*va, s32))); break;
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X': case 'b': case 'B':
            if (isLong) put((u64)PORT_VA_ARG(*va, long long));
            else put(PortSlotInt(PORT_VA_ARG(*va, s32)));
            break;
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
            if (isVector) put(PortSlotPtr(PORT_VA_ARG(*va, void*)));
            else put(PortSlotDouble(PORT_VA_ARG(*va, double)));
            break;
        case '\0': return n;  // '%' no fim: o formatador também para
        default: break;        // conversão desconhecida: o formatador não consome argumento
        }
        if (!*p) break;
    }
    return n;
}

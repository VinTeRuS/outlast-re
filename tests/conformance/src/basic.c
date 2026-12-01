#include "t.h"
void run(void) {
    P("hello %d %u %x %08x %llx\n", -5, 7u, 255u, 0xbeefu, 0x123456789abcdefULL);
}

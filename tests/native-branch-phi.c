#include <stdint.h>
#include <stdio.h>

extern int32_t choose_phi(_Bool flag);

int main(void) {
    const int32_t yes = choose_phi(1);
    const int32_t no = choose_phi(0);
    if (yes != 41 || no != 42) return 1;
    puts("phi: 41 42");
    return 0;
}

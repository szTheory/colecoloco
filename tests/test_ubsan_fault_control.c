#include <limits.h>

int main(void)
{
    volatile int maximum = INT_MAX;
    volatile int one = 1;
    volatile int overflow = maximum + one;
    return overflow == INT_MIN ? 0 : 1;
}

/* A test of the loader of NVN.
 *
 * The game asks for the functions of NVN by name, through nvnBootstrapLoader. The
 * test asks for the names the game uses and checks that the runtime answers with a
 * function for every one of them, and that the device's answers have the shape the
 * SDK has.
 *
 * Build and run it with tools/nvn/test_nvn.py
 */
#include "nn_stub.h"
#include "nvn.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* the loader the game calls */
uint64_t nvnBootstrapLoader(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3);

static int failures = 0;

static void check(const char *what, int good)
{
    printf("%s: %s\n", what, good ? "yes" : "NO");
    if (!good)
        failures++;
}

int main(void)
{
    printf("the runtime knows %u names\n", nvn_name_count());
    check("there are names", nvn_name_count() > 100);

    /* every name the runtime knows gives a function */
    uint32_t answered = 0;
    for (uint32_t i = 0; i < nvn_name_count(); i++) {
        const char *name = nvn_name_at(i);
        if (nvn_bootstrap_loader(name))
            answered++;
    }
    printf("  %u of %u names gave a function\n", answered, nvn_name_count());
    check("every name gives a function", answered == nvn_name_count());

    /* the loader the game calls gives the same */
    uint64_t fn = nvnBootstrapLoader((uint64_t)(uintptr_t)"nvnDeviceGetInteger", 0, 0, 0);
    check("the loader gives a function", fn != 0);

    /* a name that does not exist gives nothing */
    fn = nvnBootstrapLoader((uint64_t)(uintptr_t)"nvnNotARealFunction", 0, 0, 0);
    check("a name that does not exist gives nothing", fn == 0);
    printf("  the names that were asked for and are not there: %u\n",
           nvn_missing_count());

    /* the device's answers */
    int32_t value = -1;
    int ok = nvn_device_get_integer(1, &value);
    check("the device answers a property", ok);
    printf("  the property 1 is %d\n", value);

    value = -1;
    ok = nvn_device_get_integer(1000, &value);
    check("a property that is not there is zero", !ok && value == 0);

    /* the memory: a pool is made and mapped */
    uint64_t pool = nvn_pool_create(0x10000, 0);
    check("the pool is made", pool != 0);
    uint64_t memory = nvn_pool_map(pool);
    check("the pool has memory", memory != 0);
    printf("  the pool is at 0x%llx, %llu bytes\n",
           (unsigned long long)memory, (unsigned long long)nvn_pool_size(pool));

    /* the memory can be written to and read from */
    if (memory) {
        *(uint32_t *)memory = 0x12345678;
        check("the memory keeps what was written", *(uint32_t *)memory == 0x12345678);
    }

    /* a buffer in the pool */
    uint64_t buffer = nvn_buffer_create(pool, 0x100, 0x200);
    check("the buffer is made", buffer != 0);
    check("the buffer has its place", nvn_buffer_address(buffer) == memory + 0x100);
    check("the buffer has its size", nvn_buffer_size(buffer) == 0x200);

    printf("\n%d failures\n", failures);
    return failures ? 1 : 0;
}

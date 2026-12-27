/* Build on a host (from repo root):
 * cc -std=gnu11 -ffunction-sections -fdata-sections -Icomponents/papp_abi/include \
 *   -Ipapp-sdk/include tests/host/mscd_abi_test.c papp-sdk/runtime/papp_api.c \
 *   -Wl,--gc-sections -o /tmp/mscd_abi_test && /tmp/mscd_abi_test
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "papp/papp.h"
extern papp_import_t __papp_imports[];
static int start_r;
static int fake_start(const papp_mscd_cfg_t *cfg)
{
    assert(cfg && cfg->volume && cfg->size == 4096 && !cfg->read_only);
    return start_r;
}
static int fake_state(void) { return PAPP_MSCD_RUNNING | PAPP_MSCD_MOUNTED | PAPP_MSCD_DIRTY; }
static uint32_t fake_generation(void) { return 7; }
int main(void)
{
    papp_import_t *im = &__papp_imports[18];
    assert(im->id == PAPP_IF_MSCD && im->min_version == 1 && im->flags == PAPP_IMPORT_OPTIONAL);
    assert(papp_mscd() == NULL);            /* an older launcher: cleanly absent */
    papp_if_mscd_t mscd = { .hdr = { PAPP_IF_MSCD, PAPP_IF_MSCD_VER, sizeof(papp_if_mscd_t) },
                            .start = fake_start, .state = fake_state,
                            .generation = fake_generation };
    im->iface = &mscd;
    assert(papp_mscd() == &mscd);
    static uint8_t volume[4096];
    papp_mscd_cfg_t cfg = { .volume = volume, .size = sizeof volume };
    assert(papp_mscd()->start(&cfg) == PAPP_E_OK);
    assert(papp_mscd()->state() & PAPP_MSCD_DIRTY);
    assert(papp_mscd()->generation() == 7);
    puts("MSCD ABI: optional import, absent on old launchers, cfg/state/generation passed");
    return 0;
}

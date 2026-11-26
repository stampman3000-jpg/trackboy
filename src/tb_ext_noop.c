#include "tb_ext.h"

static const TbExtHooks NOOP_ENGINE_HOOKS = {0};
static const TbAdapterExtHooks NOOP_ADAPTER_HOOKS = {0};

const TbExtHooks *tb_ext_hooks_get(void) {
    return &NOOP_ENGINE_HOOKS;
}

const TbAdapterExtHooks *tb_adapter_ext_hooks_get(void) {
    return &NOOP_ADAPTER_HOOKS;
}

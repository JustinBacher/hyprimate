#include "../../../examples/shaders/hyprimate_wasm_v1.h"

static uint32_t instance_counter;

HYPRIMATE_ENTRY("counter")
int32_t counter(void) {
    HyprimateParameterV1 value = {0};
    value.words[0] = ++instance_counter;
    return hyprimate_set_parameter(0, &value);
}

HYPRIMATE_ENTRY("bad_range")
int32_t bad_range(void) {
    return hyprimate_frame((HyprimateFrameV1 *)(uintptr_t)0x7ffffff0u);
}

HYPRIMATE_ENTRY("bad_alignment")
int32_t bad_alignment(void) {
    return hyprimate_frame((HyprimateFrameV1 *)(uintptr_t)1u);
}

HYPRIMATE_ENTRY("trap")
int32_t trap(void) {
    __builtin_trap();
}

HYPRIMATE_ENTRY("fuel")
int32_t fuel(void) {
    volatile uint32_t value = 0;
    for (;;) value++;
}

HYPRIMATE_ENTRY("grow_memory")
int32_t grow_memory(void) {
    return __builtin_wasm_memory_grow(0, 1024) == (uint32_t)-1 ? 0 : 1;
}

HYPRIMATE_ENTRY("call_budget")
int32_t call_budget(void) {
    HyprimateFrameV1 frame = {0};
    for (uint32_t i = 0; i < 65; ++i) hyprimate_frame(&frame);
    return 0;
}

HYPRIMATE_ENTRY("healthy")
int32_t healthy(void) {
    HyprimateParameterV1 value = {0};
    value.words[0] = 0x51a7u;
    return hyprimate_set_parameter(1, &value);
}

HYPRIMATE_ENTRY("wrong_signature")
int64_t wrong_signature(void) {
    return 0;
}

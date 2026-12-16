/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Ask a libfuturo build, through its public header only, what it offers for
 * two profile ids. synthetic-v1 is the positive control. scv-epoch-ntsc-v1
 * is a name MappyHour chose for this probe; libfuturo does not define it.
 */
#include <libfuturo/libfuturo.h>

#include <stdio.h>

typedef struct probe_result {
    lf_status profile;
    lf_status capability;
    uint32_t supported;
    lf_status create;
    int has_handle;
} probe_result;

static probe_result probe(const char *id)
{
    probe_result result;
    lf_profile profile = {.struct_size = sizeof(profile)};
    lf_instance *instance = NULL;

    result.supported = 0U;
    result.profile = lf_get_profile(id, NULL, &profile);
    result.capability = lf_get_capability(id, NULL, LF_CAP_LOGICAL_INPUT,
                                          &result.supported);
    result.create = lf_create(id, NULL, &instance);
    result.has_handle = instance != NULL;
    (void)lf_destroy(&instance);

    printf("%s profile=%d capability=%d supported=%u create=%d handle=%s\n",
           id, (int)result.profile, (int)result.capability,
           (unsigned int)result.supported, (int)result.create,
           result.has_handle ? "set" : "null");
    return result;
}

int main(void)
{
    const probe_result control = probe("synthetic-v1");
    const probe_result scv = probe("scv-epoch-ntsc-v1");
    const int control_ok = control.profile == LF_OK &&
                           control.capability == LF_OK &&
                           control.supported == 1U &&
                           control.create == LF_OK && control.has_handle;
    const int gap_holds = scv.profile != LF_OK && scv.capability != LF_OK &&
                          scv.supported == 0U && scv.create != LF_OK &&
                          !scv.has_handle;

    return control_ok && gap_holds ? 0 : 1;
}

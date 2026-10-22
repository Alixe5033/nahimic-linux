/* Minimal LADSPA 1.1 ABI declarations.
 *
 * Only the structures the host dlopen()s are declared; the layout matches the
 * LADSPA specification, so PipeWire's filter-chain (type = ladspa) and any
 * other LADSPA host can load the plugin. The real ladspa.h from the SDK is
 * not required to build a plugin, only the exact struct layout.
 */
#ifndef NH_LADSPA_ABI_H
#define NH_LADSPA_ABI_H

#include <stdint.h>

typedef int LADSPA_Properties;
typedef int LADSPA_PortDescriptor;
typedef int LADSPA_PortRangeHintDescriptor;

typedef struct _LADSPA_PortRangeHint {
    LADSPA_PortRangeHintDescriptor HintDescriptor;
    float LowerBound;
    float UpperBound;
} LADSPA_PortRangeHint;

typedef struct _LADSPA_Descriptor LADSPA_Descriptor;

typedef struct {
    unsigned long Index;
    LADSPA_PortDescriptor PortDescriptor;
} LADSPA_PortEntry;

typedef void *LADSPA_Handle;

struct _LADSPA_Descriptor {
    unsigned long UniqueID;
    const char *Label;
    LADSPA_Properties Properties;
    const char *Name;
    const char *Maker;
    const char *Copyright;
    unsigned long PortCount;
    const LADSPA_PortDescriptor *PortDescriptors;
    const char **PortNames;
    const LADSPA_PortRangeHint *PortRangeHints;
    void *ImplementationData;
    LADSPA_Handle (*instantiate)(const LADSPA_Descriptor *Descriptor, unsigned long SampleRate);
    void (*connect_port)(LADSPA_Handle Instance, unsigned long Port, float *DataLocation);
    void (*activate)(LADSPA_Handle Instance);
    void (*run)(LADSPA_Handle Instance, unsigned long SampleCount);
    void (*run_adding)(LADSPA_Handle Instance, unsigned long SampleCount);
    void (*set_run_adding_gain)(LADSPA_Handle Instance, float Gain);
    void (*deactivate)(LADSPA_Handle Instance);
    void (*cleanup)(LADSPA_Handle Instance);
};

#define LADSPA_PORT_INPUT   0x1
#define LADSPA_PORT_OUTPUT  0x2
#define LADSPA_PORT_CONTROL 0x4
#define LADSPA_PORT_AUDIO   0x8

#define LADSPA_IS_PORT_INPUT(d)   (((d) & LADSPA_PORT_INPUT) != 0)
#define LADSPA_IS_PORT_OUTPUT(d)  (((d) & LADSPA_PORT_OUTPUT) != 0)
#define LADSPA_IS_PORT_CONTROL(d) (((d) & LADSPA_PORT_CONTROL) != 0)
#define LADSPA_IS_PORT_AUDIO(d)   (((d) & LADSPA_PORT_AUDIO) != 0)

#define LADSPA_PROPERTY_REALTIME 0x1
#define LADSPA_PROPERTY_HARD_RT_CAPABLE 0x2

#define LADSPA_HINT_TOGGLED 0x40
#define LADSPA_HINT_DEFAULT_0 0x200

#endif

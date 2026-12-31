/* journey360 (round 12): a Vulkan that does nothing, for costing the renderer's own code: tools/rsx_replay_vk.c built
 * for ppc64 (tools/xsdk/build_replay_cost.sh) runs the draw engine and the Vulkan backend as the console does, under
 * qemu with the Xenon cost model (tools/jobcost/xenon_cost.c). Every object is a fresh number, memory is malloc'd,
 * commands return at once; the HLSL translator answers a stub. Built with -Ddlopen=null_dlopen -Ddlsym=null_dlsym. */
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3types.h"

static uint64_t s_h = 0x1000;
static uint64_t nh(void) { return __atomic_add_fetch(&s_h, 16, __ATOMIC_RELAXED); }
static VkResult ok(void) { return VK_SUCCESS; }
static void nothing(void) {}
static VkResult create4(void* d, const void* i, const void* a, uint64_t* out) { (void)d; (void)i; (void)a; *out = nh(); return VK_SUCCESS; }

/* sizes by handle: what images and buffers ask for */
enum { NS = 1 << 16 };
static struct { uint64_t h, size; } s_size[NS];
static void put(uint64_t h, uint64_t v) { uint32_t i = (uint32_t)(h >> 4) & (NS - 1); while (s_size[i].h && s_size[i].h != h) i = (i + 1) & (NS - 1); s_size[i].h = h; s_size[i].size = v; }
static uint64_t get(uint64_t h) { uint32_t i = (uint32_t)(h >> 4) & (NS - 1); while (s_size[i].h && s_size[i].h != h) i = (i + 1) & (NS - 1); return s_size[i].size; }
#define H(x) ((uint64_t)(uintptr_t)(x))

static VkResult n_inst(const void* i, const void* a, VkInstance* o) { (void)i; (void)a; *o = (VkInstance)(uintptr_t)calloc(1, 64); return VK_SUCCESS; }
static VkResult n_phys(VkInstance i, uint32_t* n, VkPhysicalDevice* o) { (void)i; if (o) *o = (VkPhysicalDevice)(uintptr_t)0x100; *n = 1; return VK_SUCCESS; }
static void n_props(VkPhysicalDevice p, VkPhysicalDeviceProperties* o)
{
    (void)p; memset(o, 0, sizeof *o);
    o->apiVersion = VK_API_VERSION_1_0; o->deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU; strcpy(o->deviceName, "null");
    VkPhysicalDeviceLimits* l = &o->limits;
    l->maxImageDimension2D = l->maxImageDimensionCube = l->maxFramebufferWidth = l->maxFramebufferHeight = 8192;
    l->maxUniformBufferRange = 65536; l->minUniformBufferOffsetAlignment = 32; l->minStorageBufferOffsetAlignment = 32;
    l->maxPushConstantsSize = 256; l->maxBoundDescriptorSets = 4; l->maxColorAttachments = 4; l->maxSamplerAnisotropy = 16;
    l->maxVertexInputBindings = 16; l->maxVertexInputAttributes = 16; l->maxVertexInputBindingStride = 1020;
    l->maxPerStageDescriptorSamplers = l->maxPerStageDescriptorSampledImages = 32; l->nonCoherentAtomSize = 128;
    l->optimalBufferCopyOffsetAlignment = 16; l->optimalBufferCopyRowPitchAlignment = 16; l->timestampPeriod = 1.0f;
    l->maxViewports = 1; l->maxMemoryAllocationCount = 65536; l->framebufferColorSampleCounts = 1; l->maxDescriptorSetUniformBuffers = 72;
}
static void n_qf(VkPhysicalDevice p, uint32_t* n, VkQueueFamilyProperties* o)
{ (void)p; *n = 1; if (o) { memset(o, 0, sizeof *o); o->queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT; o->queueCount = 1; o->timestampValidBits = 64; } }
static void n_mem(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties* o)
{
    (void)p; memset(o, 0, sizeof *o); o->memoryTypeCount = 2; o->memoryHeapCount = 1; o->memoryHeaps[0].size = 512u << 20;
    o->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    o->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    o->memoryTypes[1].propertyFlags = o->memoryTypes[0].propertyFlags | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
}
static void n_fmt(VkPhysicalDevice p, VkFormat f, VkFormatProperties* o) { (void)p; (void)f; o->linearTilingFeatures = o->optimalTilingFeatures = 0x1FFFF; o->bufferFeatures = 0x1FFFF; }
static void n_feat(VkPhysicalDevice p, VkPhysicalDeviceFeatures* o) { (void)p; memset(o, 0, sizeof *o); o->depthBounds = o->depthClamp = o->samplerAnisotropy = 1; o->independentBlend = 1; }
static VkResult n_ext(VkPhysicalDevice p, const char* l, uint32_t* n, VkExtensionProperties* o) { (void)p; (void)l; (void)o; *n = 0; return VK_SUCCESS; }
static VkResult n_dev(VkPhysicalDevice p, const void* i, const void* a, VkDevice* o) { (void)p; (void)i; (void)a; *o = (VkDevice)(uintptr_t)calloc(1, 64); return VK_SUCCESS; }
static void n_queue(VkDevice d, uint32_t f, uint32_t i, VkQueue* o) { (void)d; (void)f; (void)i; *o = (VkQueue)(uintptr_t)0x200; }
static VkResult n_img(VkDevice d, const VkImageCreateInfo* i, const void* a, uint64_t* o)
{
    (void)d; (void)a; *o = nh();
    uint64_t n = 0;
    for (uint32_t m = 0; m < i->mipLevels; m++) n += (uint64_t)((i->extent.width >> m) + 31u) * ((i->extent.height >> m) + 31u) * 8u;
    put(*o, n * i->arrayLayers);
    return VK_SUCCESS;
}
static VkResult n_buf(VkDevice d, const VkBufferCreateInfo* i, const void* a, uint64_t* o) { (void)d; (void)a; *o = nh(); put(*o, i->size); return VK_SUCCESS; }
static void n_req(VkDevice d, uint64_t h, VkMemoryRequirements* o) { (void)d; o->size = (get(h) + 4095) & ~4095ull; o->alignment = 4096; o->memoryTypeBits = 3; }
static VkResult n_alloc(VkDevice d, const VkMemoryAllocateInfo* i, const void* a, uint64_t* o)
{ (void)d; (void)a; void* p = NULL; if (posix_memalign(&p, 4096, i->allocationSize + 4096)) return VK_ERROR_OUT_OF_HOST_MEMORY; *o = H(p); return VK_SUCCESS; }
static void n_free(VkDevice d, uint64_t m, const void* a) { (void)d; (void)a; free((void*)(uintptr_t)m); }
static VkResult n_map(VkDevice d, uint64_t m, VkDeviceSize off, VkDeviceSize n, uint32_t f, void** o) { (void)d; (void)n; (void)f; *o = (char*)(uintptr_t)m + off; return VK_SUCCESS; }
static VkResult n_cb(VkDevice d, const VkCommandBufferAllocateInfo* i, VkCommandBuffer* o) { (void)d; for (uint32_t k = 0; k < i->commandBufferCount; k++) o[k] = (VkCommandBuffer)(uintptr_t)nh(); return VK_SUCCESS; }
static VkResult n_sets(VkDevice d, const VkDescriptorSetAllocateInfo* i, uint64_t* o) { (void)d; for (uint32_t k = 0; k < i->descriptorSetCount; k++) o[k] = nh(); return VK_SUCCESS; }
static VkResult n_pipes(VkDevice d, uint64_t c, uint32_t n, const void* i, const void* a, uint64_t* o) { (void)d; (void)c; (void)i; (void)a; for (uint32_t k = 0; k < n; k++) o[k] = nh(); return VK_SUCCESS; }
static VkResult n_query(VkDevice d, uint64_t p, uint32_t f, uint32_t n, size_t sz, void* o, VkDeviceSize st, uint32_t fl)
{ (void)d; (void)p; (void)f; (void)n; (void)st; (void)fl; memset(o, 0, sz); return VK_SUCCESS; }

static void* find(const char* s);
static void* n_gpa(void* i, const char* s) { (void)i; return find(s); }
static void* find(const char* s)
{
    static const struct { const char* n; void* f; } t[] = {
        { "vkCreateInstance", n_inst }, { "vkEnumeratePhysicalDevices", n_phys }, { "vkGetPhysicalDeviceProperties", n_props },
        { "vkGetPhysicalDeviceQueueFamilyProperties", n_qf }, { "vkGetPhysicalDeviceMemoryProperties", n_mem },
        { "vkGetPhysicalDeviceFormatProperties", n_fmt }, { "vkGetPhysicalDeviceFeatures", n_feat },
        { "vkEnumerateDeviceExtensionProperties", n_ext }, { "vkCreateDevice", n_dev }, { "vkGetDeviceQueue", n_queue },
        { "vkGetDeviceProcAddr", n_gpa }, { "vkGetInstanceProcAddr", n_gpa },
        { "vkCreateImage", n_img }, { "vkCreateBuffer", n_buf }, { "vkGetImageMemoryRequirements", n_req },
        { "vkGetBufferMemoryRequirements", n_req }, { "vkAllocateMemory", n_alloc }, { "vkFreeMemory", n_free }, { "vkMapMemory", n_map },
        { "vkAllocateCommandBuffers", n_cb }, { "vkAllocateDescriptorSets", n_sets }, { "vkCreateGraphicsPipelines", n_pipes },
        { "vkGetQueryPoolResults", n_query },
        { "vkCreateBufferView", create4 } };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, s)) return t[i].f;
    if (!strncmp(s, "vkCreate", 8)) return create4;
    if (!strncmp(s, "vkCmd", 5) || !strncmp(s, "vkDestroy", 9) || !strncmp(s, "vkUnmap", 7) || !strncmp(s, "vkUpdate", 8)) return nothing;
    if (strstr(s, "KHR") || strstr(s, "EXT")) return NULL;
    return ok;
}
void* null_dlopen(const char* n, int f) { (void)n; (void)f; return (void*)1; }
void* null_dlsym(void* l, const char* s) { (void)l; return find(s); }
char* null_dlerror(void) { return "none"; }

/* rsx_shader_spirv.cpp's: a module of the header alone */
int rsx_hlsl_to_spirv_available(void) { return 1; }
void rsx_hlsl_to_spirv_set_xenos(int on) { (void)on; }
int rsx_hlsl_to_spirv(const char* hlsl, int stage, u32* words, u32 max_words, u32* out_words, char* log, u32 log_size)
{ (void)hlsl; (void)stage; (void)log; (void)log_size; if (max_words < 5) return -1; words[0] = 0x07230203; words[1] = 0x10000; words[2] = words[4] = 0; words[3] = 1; *out_words = 5; return 0; }
void rsx_hlsl_to_spirv_cache_stats(void* o) { memset(o, 0, 12); }
void rsx_hlsl_to_spirv_cache_reset(void) {}

#ifdef J360_MEMSTAT
/* build_replay_cost.sh MEMSTAT=1: who copies or clears how much in the costed frames (linked with --wrap) */
extern void* __real_memcpy(void*, const void*, size_t);
extern void* __real_memset(void*, int, size_t);
extern volatile unsigned char j360_job_mark[256];
int j360_memstat_on;
static struct { void* at; int set; unsigned long long n, b; } s_ms[4096];
static void ms_note(void* at, int set, size_t n)
{
    uint32_t i = ((uint32_t)(uintptr_t)at >> 2) & 4095u;
    while (s_ms[i].at && (s_ms[i].at != at || s_ms[i].set != set)) i = (i + 1) & 4095u;
    s_ms[i].at = at; s_ms[i].set = set; s_ms[i].n++; s_ms[i].b += n;
}
void* __wrap_memcpy(void* d, const void* s, size_t n) { if (j360_memstat_on) ms_note(__builtin_return_address(0), 0, n); return __real_memcpy(d, s, n); }
void* __wrap_memset(void* d, int c, size_t n) { if (j360_memstat_on) ms_note(__builtin_return_address(0), 1, n); return __real_memset(d, c, n); }
void j360_memstat_print(int frames)
{
    for (int k = 0; k < 24; k++) {
        int b = -1;
        for (int i = 0; i < 4096; i++) if (s_ms[i].at && (b < 0 || s_ms[i].b > s_ms[b].b)) b = i;
        if (b < 0 || !s_ms[b].b) break;
        fprintf(stderr, "[mem] %s %p: %.1f calls, %.0f bytes a frame\n", s_ms[b].set ? "set" : "cpy", s_ms[b].at, (double)s_ms[b].n / frames, (double)s_ms[b].b / frames);
        s_ms[b].b = 0;
    }
}
#endif

// Vulkan for Windows programs, and for Mesa, which makes OpenGL of it. This takes the place that the Vulkan loader has on a PC, above two drivers:
// KosmicKrisp, Mesa's own for Metal 4 (iOS 26, A14), a library next to this one, and MoltenVK, a part of this library, which lacks much that Direct3D 12
// needs. OpenGL stays on MoltenVK, which our Mesa has been adapted to.
// A program that ends leaves its Vulkan objects behind, as on a PC. There the driver frees them with the process. Here the process is the app, so what each
// device was asked for is kept in a list, and freed when the program has ended (Session.m).
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <dlfcn.h>
#include <os/lock.h>
#include <stdlib.h>
#include <string.h>
#define VK_USE_PLATFORM_METAL_EXT
#include <vulkan/vulkan.h>
#include "Gamescope.h"

// In the order in which they are destroyed
#define SINGLE(X) X(Framebuffer) X(PipelineCache) X(PipelineLayout) X(DescriptorUpdateTemplate) X(DescriptorPool) X(DescriptorSetLayout) X(ShaderModule) \
    X(Sampler) X(SamplerYcbcrConversion) X(QueryPool) X(Semaphore) X(Fence) X(Event) X(PrivateDataSlot) X(CommandPool) X(BufferView) X(ImageView) X(Buffer) X(Image)
#define ALL(X) X(Pipeline) X(RenderPass) SINGLE(X)
#define MORE(X) X(CreateRenderPass) X(CreateRenderPass2) X(CreateGraphicsPipelines) X(CreateComputePipelines) X(CreateSwapchainKHR) X(DestroySwapchainKHR) \
    X(AllocateMemory) X(FreeMemory) X(DeviceWaitIdle) X(DestroyDevice)
enum {
#define X(T) A_##T,
    ALL(X)
#undef X
    A_Swapchain, A_Memory, KINDS
};
static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
enum { MOLTENVK, KOSMICKRISP };
static struct driver { PFN_vkGetInstanceProcAddr of_instance; } drivers[2] = { { vkGetInstanceProcAddr } };
#define SLOTS 16
static struct device {
    VkDevice device;
    CFMutableDictionaryRef made;
    int driver;
    PFN_vkGetDeviceProcAddr of_device;
#define X(T) PFN_vkCreate##T Create##T;
    SINGLE(X)
#undef X
#define X(T) PFN_vkDestroy##T Destroy##T;
    ALL(X)
#undef X
#define X(F) PFN_vk##F F;
    MORE(X)
#undef X
} devices[SLOTS];
static struct { VkInstance instance; int driver; bool direct3d12; } instances[SLOTS];
static CFMutableDictionaryRef surfaces;  // and the instance of each
static PFN_vkQueuePresentKHR present_of[2];
static _Atomic uint64_t pictures;
uint64_t vulkan_pictures(void) { return pictures; }

static struct device *of(VkDevice d) {
    for (int i = 0; i < SLOTS; i++) if (devices[i].device == d) return &devices[i];
    abort();
}
static inline void release_object(struct device *d, long kind, void *object) {
    switch (kind) {
#define X(T) case A_##T: d->Destroy##T(d->device, object, NULL); break;
        ALL(X)
#undef X
        case A_Swapchain: d->DestroySwapchainKHR(d->device, object, NULL); break;
        case A_Memory: d->FreeMemory(d->device, object, NULL); break;
    }
}

struct sweep { struct device *d; long kind; };
static void release_one(const void *key, const void *value, void *context) {
    struct sweep *pass = context;
    if ((long)value == pass->kind) release_object(pass->d, pass->kind, (void *)key);
}

static void note(struct device *d, long kind, void *object, bool made) {
    if (!object) return;
    os_unfair_lock_lock(&lock);
    if (made) CFDictionarySetValue(d->made, object, (void *)kind); else CFDictionaryRemoveValue(d->made, object);
    os_unfair_lock_unlock(&lock);
}
#define X(T) static VkResult VKAPI_CALL create_##T(VkDevice dev, const Vk##T##CreateInfo *info, const VkAllocationCallbacks *a, Vk##T *out) { \
    struct device *d = of(dev); VkResult r = d->Create##T(dev, info, a, out); if (r == VK_SUCCESS) note(d, A_##T, *out, true); return r; }
SINGLE(X) X(RenderPass)
#undef X
#define X(T) static void VKAPI_CALL destroy_##T(VkDevice dev, Vk##T object, const VkAllocationCallbacks *a) { struct device *d = of(dev); note(d, A_##T, object, false); d->Destroy##T(dev, object, a); }
ALL(X)
#undef X
static VkResult VKAPI_CALL create_RenderPass2(VkDevice dev, const VkRenderPassCreateInfo2 *info, const VkAllocationCallbacks *a, VkRenderPass *out) {
    struct device *d = of(dev);
    VkResult r = d->CreateRenderPass2(dev, info, a, out);
    if (r == VK_SUCCESS) note(d, A_RenderPass, *out, true);
    return r;
}
// Keep the driver call outside the lock. A partial failure can still
// produce handles after an empty slot.
static void note_pipelines(struct device *d, uint32_t n, const VkPipeline *out) {
    if (n == 1) { note(d, A_Pipeline, out[0], true); return; }
    uint32_t i = 0;
    while (i < n && !out[i]) i++;
    if (i == n) return;
    os_unfair_lock_lock(&lock);
    for (; i < n; i++) if (out[i]) CFDictionarySetValue(d->made, out[i], (void *)A_Pipeline);
    os_unfair_lock_unlock(&lock);
}
// Some of several can fail, and then the others are there all the same.
static VkResult VKAPI_CALL create_graphics(VkDevice dev, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo *info, const VkAllocationCallbacks *a, VkPipeline *out) {
    struct device *d = of(dev);
    memset(out, 0, n * sizeof *out);
    VkResult r;
    @autoreleasepool { r = d->CreateGraphicsPipelines(dev, cache, n, info, a, out); }
    note_pipelines(d, n, out);
    return r;
}
static VkResult VKAPI_CALL create_compute(VkDevice dev, VkPipelineCache cache, uint32_t n, const VkComputePipelineCreateInfo *info, const VkAllocationCallbacks *a, VkPipeline *out) {
    struct device *d = of(dev);
    memset(out, 0, n * sizeof *out);
    VkResult r;
    @autoreleasepool { r = d->CreateComputePipelines(dev, cache, n, info, a, out); }
    note_pipelines(d, n, out);
    return r;
}
static VkResult VKAPI_CALL create_swapchain(VkDevice dev, const VkSwapchainCreateInfoKHR *info, const VkAllocationCallbacks *a, VkSwapchainKHR *out) {
    struct device *d = of(dev);
    VkResult r = d->CreateSwapchainKHR(dev, info, a, out);
    if (r == VK_SUCCESS) note(d, A_Swapchain, *out, true);
    return r;
}
static void VKAPI_CALL destroy_swapchain(VkDevice dev, VkSwapchainKHR object, const VkAllocationCallbacks *a) { struct device *d = of(dev); note(d, A_Swapchain, object, false); d->DestroySwapchainKHR(dev, object, a); }
static VkResult VKAPI_CALL allocate(VkDevice dev, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *a, VkDeviceMemory *out) {
    struct device *d = of(dev);
    VkResult r = d->AllocateMemory(dev, info, a, out);
    if (r == VK_SUCCESS) note(d, A_Memory, *out, true);
    return r;
}
static void VKAPI_CALL free_memory(VkDevice dev, VkDeviceMemory object, const VkAllocationCallbacks *a) { struct device *d = of(dev); note(d, A_Memory, object, false); d->FreeMemory(dev, object, a); }

// The device and what is left of its objects. Returns how many there were.
static int drop_device_with_allocator(struct device *d, const VkAllocationCallbacks *allocator) {
    VkDevice dev = d->device;
    long n = CFDictionaryGetCount(d->made);
    void **object = malloc((n + 1) * sizeof *object), **kind = malloc((n + 1) * sizeof *kind);
    if (object && kind) {
        CFDictionaryGetKeysAndValues(d->made, (const void **)object, (const void **)kind);
        for (long k = 0; k < KINDS; k++)
            for (long i = 0; i < n; i++) if ((long)kind[i] == k) release_object(d, k, object[i]);
    } else {
        // Low memory at shutdown. Walk the stable table in the same destruction order.
        for (struct sweep pass = {d, 0}; pass.kind < KINDS; pass.kind++)
            CFDictionaryApplyFunction(d->made, release_one, &pass);
    }
    free(object); free(kind);
    d->DestroyDevice(dev, allocator);
    os_unfair_lock_lock(&lock);
    CFRelease(d->made);
    d->made = NULL; d->device = NULL;
    os_unfair_lock_unlock(&lock);
    return (int)n;
}
static int drop_device(struct device *d) { return drop_device_with_allocator(d, NULL); }
static void VKAPI_CALL destroy_device(VkDevice d, const VkAllocationCallbacks *a) { if (d) drop_device_with_allocator(of(d), a); }

static VkInstance an_instance(int driver) {
    for (int i = 0; i < SLOTS; i++) if (instances[i].instance && instances[i].driver == driver) return instances[i].instance;
    return NULL;
}
// Wine has instances of its own beside the program's, of an older version, which do not know all functions.
static PFN_vkVoidFunction known(int driver, const char *name) {
    PFN_vkVoidFunction f = NULL;
    for (int i = 0; i < SLOTS && !f; i++) if (instances[i].instance && instances[i].driver == driver) f = drivers[driver].of_instance(instances[i].instance, name);
    return f;
}
static VkResult make_device(int driver, VkPhysicalDevice physical, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *a, VkDevice *out) {
    uint32_t n = 0;
    const char **names = malloc(((size_t)info->enabledExtensionCount + 1) * sizeof *names);
    if (!names) return VK_ERROR_OUT_OF_HOST_MEMORY;
    bool subset = driver != MOLTENVK;
    for (uint32_t i = 0; i < info->enabledExtensionCount; i++) {
        const char *name = info->ppEnabledExtensionNames[i];
        if (driver == KOSMICKRISP && !strcmp(name, "VK_EXT_transform_feedback")) continue;  // see extensions()
        subset |= !strcmp(name, "VK_KHR_portability_subset");
        names[n++] = name;
    }
    // MoltenVK is not all of Vulkan, and says so with an extension that has to be turned on. Wine does not know it.
    if (!subset) names[n++] = "VK_KHR_portability_subset";
    VkDeviceCreateInfo all = *info;
    all.enabledExtensionCount = n; all.ppEnabledExtensionNames = names;
    VkInstance instance = an_instance(driver);
    PFN_vkGetInstanceProcAddr get = drivers[driver].of_instance;
    VkResult r = ((PFN_vkCreateDevice)get(instance, "vkCreateDevice"))(physical, &all, a, out);
    free(names);
    if (r != VK_SUCCESS) return r;
    PFN_vkGetDeviceProcAddr of_device = (PFN_vkGetDeviceProcAddr)get(instance, "vkGetDeviceProcAddr");
    os_unfair_lock_lock(&lock);
    struct device *d = NULL;
    for (int i = 0; i < SLOTS && !d; i++) if (!devices[i].device) d = &devices[i];
    if (d) d->made = CFDictionaryCreateMutable(NULL, 0, NULL, NULL);
    if (d && d->made) {
#define X(T) d->Create##T = (PFN_vkCreate##T)of_device(*out, "vkCreate" #T);
        SINGLE(X)
#undef X
#define X(T) d->Destroy##T = (PFN_vkDestroy##T)of_device(*out, "vkDestroy" #T);
        ALL(X)
#undef X
#define X(F) d->F = (PFN_vk##F)of_device(*out, "vk" #F);
        MORE(X)
#undef X
        d->driver = driver; d->of_device = of_device;
        present_of[driver] = (PFN_vkQueuePresentKHR)of_device(*out, "vkQueuePresentKHR");
        // find() routes extension names through core wrappers. Fill their
        // slots on devices exporting only the extension spelling.
#define ALIAS(F, suffix) if (!d->F) d->F = (PFN_vk##F)of_device(*out, "vk" #F #suffix)
        ALIAS(CreateDescriptorUpdateTemplate, KHR);
        ALIAS(DestroyDescriptorUpdateTemplate, KHR);
        ALIAS(CreateSamplerYcbcrConversion, KHR);
        ALIAS(DestroySamplerYcbcrConversion, KHR);
        ALIAS(CreatePrivateDataSlot, EXT);
        ALIAS(DestroyPrivateDataSlot, EXT);
        ALIAS(CreateRenderPass2, KHR);
#undef ALIAS
        d->device = *out;
    }
    bool tracked = d && d->made;
    os_unfair_lock_unlock(&lock);
    if (tracked) return r;
    ((PFN_vkDestroyDevice)of_device(*out, "vkDestroyDevice"))(*out, a);
    *out = NULL;
    return d ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_ERROR_TOO_MANY_OBJECTS;
}
static VkResult make_instance(int driver, const VkInstanceCreateInfo *info, const VkAllocationCallbacks *a, VkInstance *out) {
    VkResult r = ((PFN_vkCreateInstance)drivers[driver].of_instance(NULL, "vkCreateInstance"))(info, a, out);
    if (r != VK_SUCCESS) return r;
    const char *engine = info->pApplicationInfo ? info->pApplicationInfo->pEngineName : NULL;
    os_unfair_lock_lock(&lock);
    for (int i = 0; i < SLOTS; i++) if (!instances[i].instance) {
        instances[i].instance = *out;
        instances[i].driver = driver;
        instances[i].direct3d12 = engine && !strcmp(engine, "vkd3d");
        os_unfair_lock_unlock(&lock);
        return r;
    }
    os_unfair_lock_unlock(&lock);
    // As for devices, never hand back an instance we cannot dispatch or reclaim.
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)drivers[driver].of_instance(*out, "vkDestroyInstance");
    destroy(*out, a);
    *out = NULL;
    return VK_ERROR_INITIALIZATION_FAILED;
}
static VkResult present(int driver, VkQueue queue, const VkPresentInfoKHR *info) {
    VkResult r = present_of[driver](queue, info);
    bool accepted = r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
    // A rejected swapchain may share the call with one that did present.
    bool rejected = r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
#ifdef VK_EXT_present_timing
    rejected |= r == VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT;
#endif
    if (rejected && info->swapchainCount > 1 && info->pResults) {
        for (uint32_t i = 0; i < info->swapchainCount && !accepted; i++)
            accepted = info->pResults[i] == VK_SUCCESS || info->pResults[i] == VK_SUBOPTIMAL_KHR;
    }
    if (accepted) { pictures++; gamescope_shown(); }
    return r;
}
#define PER_DRIVER(D) \
    static VkResult VKAPI_CALL present_##D(VkQueue queue, const VkPresentInfoKHR *info) { return present(D, queue, info); } \
    static VkResult VKAPI_CALL create_device_##D(VkPhysicalDevice p, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *a, VkDevice *out) { return make_device(D, p, info, a, out); } \
    static VkResult VKAPI_CALL create_instance_##D(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *a, VkInstance *out) { return make_instance(D, info, a, out); }
PER_DRIVER(MOLTENVK) PER_DRIVER(KOSMICKRISP)
static PFN_vkVoidFunction theirs(VkInstance instance, const char *name) {
    for (int i = 0; i < SLOTS; i++) if (instances[i].instance == instance) return drivers[instances[i].driver].of_instance(instance, name);
    return NULL;
}
static bool moltenvks(VkInstance instance) {
    for (int i = 0; i < SLOTS; i++) if (instances[i].instance == instance) return instances[i].driver == MOLTENVK;
    return false;
}
static void VKAPI_CALL destroy_instance(VkInstance instance, const VkAllocationCallbacks *a) {
    if (!instance) return;
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)theirs(instance, "vkDestroyInstance");
    os_unfair_lock_lock(&lock);
    for (int i = 0; i < SLOTS; i++) if (instances[i].instance == instance) instances[i].instance = NULL;
    os_unfair_lock_unlock(&lock);
    destroy(instance, a);
}
static VkResult VKAPI_CALL create_surface(VkInstance instance, const VkMetalSurfaceCreateInfoEXT *info, const VkAllocationCallbacks *a, VkSurfaceKHR *out) {
    VkResult r = ((PFN_vkCreateMetalSurfaceEXT)theirs(instance, "vkCreateMetalSurfaceEXT"))(instance, info, a, out);
    if (r != VK_SUCCESS) return r;
    os_unfair_lock_lock(&lock);
    if (!surfaces) surfaces = CFDictionaryCreateMutable(NULL, 0, NULL, NULL);
    if (!surfaces) {
        os_unfair_lock_unlock(&lock);
        ((PFN_vkDestroySurfaceKHR)theirs(instance, "vkDestroySurfaceKHR"))(instance, *out, a);
        *out = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    CFDictionarySetValue(surfaces, *out, instance);
    if (moltenvks(instance)) gamescope_unfiltered++;
    os_unfair_lock_unlock(&lock);
    return r;
}
static void VKAPI_CALL destroy_surface(VkInstance instance, VkSurfaceKHR surface, const VkAllocationCallbacks *a) {
    os_unfair_lock_lock(&lock);
    if (surfaces && surface && CFDictionaryContainsKey(surfaces, surface)) {
        CFDictionaryRemoveValue(surfaces, surface);
        if (moltenvks(instance)) gamescope_unfiltered--;
    }
    os_unfair_lock_unlock(&lock);
    ((PFN_vkDestroySurfaceKHR)theirs(instance, "vkDestroySurfaceKHR"))(instance, surface, a);
}

static void release_surface(const void *key, const void *value, void *context) {
    VkInstance instance = (VkInstance)value;
    PFN_vkDestroySurfaceKHR destroy = (PFN_vkDestroySurfaceKHR)theirs(instance, "vkDestroySurfaceKHR");
    destroy(instance, (VkSurfaceKHR)key, NULL);
    if (moltenvks(instance)) gamescope_unfiltered--;
}

// Proton's Direct3D 12 (vkd3d-proton) starts only where the driver has transform feedback, and places a texture's view of a buffer at any texel. Metal has
// neither. Few games need the first (stream output), and the second only matters for views that do not begin at a multiple of 16 bytes. So it is told that they are there.
static VkResult VKAPI_CALL extensions(VkPhysicalDevice physical, const char *layer, uint32_t *count, VkExtensionProperties *out) {
    PFN_vkEnumerateDeviceExtensionProperties get = (PFN_vkEnumerateDeviceExtensionProperties)known(KOSMICKRISP, "vkEnumerateDeviceExtensionProperties");
    if (!out) { VkResult r = get(physical, layer, count, NULL); ++*count; return r; }
    uint32_t room = *count;
    VkResult r = get(physical, layer, count, out);
    if (r != VK_SUCCESS || *count == room) return r == VK_SUCCESS ? VK_INCOMPLETE : r;
    out[(*count)++] = (VkExtensionProperties){ "VK_EXT_transform_feedback", 1 };
    return r;
}
static void VKAPI_CALL properties(VkPhysicalDevice physical, VkPhysicalDeviceProperties2 *out) {
    ((PFN_vkGetPhysicalDeviceProperties2)known(KOSMICKRISP, "vkGetPhysicalDeviceProperties2"))(physical, out);
    for (VkBaseOutStructure *s = out->pNext; s; s = s->pNext) switch ((int)s->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES: {
            VkPhysicalDeviceVulkan13Properties *p = (void *)s;
            p->storageTexelBufferOffsetSingleTexelAlignment = p->uniformTexelBufferOffsetSingleTexelAlignment = VK_TRUE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT:
            ((VkPhysicalDeviceTransformFeedbackPropertiesEXT *)s)->transformFeedbackQueries = VK_TRUE;
    }
}
static void VKAPI_CALL nothing(void) {}
// The loader always has this one, whatever the driver has.
static VkResult VKAPI_CALL no_matrices(VkPhysicalDevice physical, uint32_t *count, VkCooperativeMatrixPropertiesKHR *out) { *count = 0; return VK_SUCCESS; }

__attribute__((visibility("default"))) PFN_vkVoidFunction VKAPI_CALL vulkan_of_device(VkDevice device, const char *name);
__attribute__((visibility("default"))) PFN_vkVoidFunction VKAPI_CALL vulkan_of_instance(VkInstance instance, const char *name);
static PFN_vkVoidFunction VKAPI_CALL kosmickrisp_of_instance(VkInstance instance, const char *name);
struct entry { const char *name; void *function; };
static void *find(const struct entry *table, size_t entries, const char *name) {
    size_t n = strlen(name);
    if (n > 3 && (!strcmp(name + n - 3, "KHR") || !strcmp(name + n - 3, "EXT"))) n -= 3;  // the names from before they became part of Vulkan
    for (size_t i = 0; i < entries; i++) if (strlen(table[i].name) == n && !strncmp(table[i].name, name, n)) return table[i].function;
    return NULL;
}
#define IN(table, name) (PFN_vkVoidFunction)find(table, sizeof table / sizeof *table, name)
static PFN_vkVoidFunction ours(int driver, const char *name) {
    static const struct entry both[] = {
#define X(T) { "vkCreate" #T, create_##T },
        SINGLE(X) X(RenderPass) X(RenderPass2)
#undef X
#define X(T) { "vkDestroy" #T, destroy_##T },
        ALL(X)
#undef X
        { "vkCreateGraphicsPipelines", create_graphics }, { "vkCreateComputePipelines", create_compute }, { "vkAllocateMemory", allocate }, { "vkFreeMemory", free_memory },
        { "vkCreateSwapchain", create_swapchain }, { "vkDestroySwapchain", destroy_swapchain }, { "vkCreateMetalSurface", create_surface }, { "vkDestroySurface", destroy_surface },
        { "vkDestroyInstance", destroy_instance }, { "vkDestroyDevice", destroy_device }, { "vkGetDeviceProcAddr", vulkan_of_device },
    };
    static const struct entry each[2][4] = {
        { { "vkCreateInstance", create_instance_MOLTENVK }, { "vkCreateDevice", create_device_MOLTENVK }, { "vkGetInstanceProcAddr", vulkan_of_instance }, { "vkQueuePresent", present_MOLTENVK } },
        { { "vkCreateInstance", create_instance_KOSMICKRISP }, { "vkCreateDevice", create_device_KOSMICKRISP }, { "vkGetInstanceProcAddr", kosmickrisp_of_instance }, { "vkQueuePresent", present_KOSMICKRISP } },
    };
    PFN_vkVoidFunction f = IN(each[driver], name);
    return f ? f : IN(both, name);
}
PFN_vkVoidFunction VKAPI_CALL vulkan_of_device(VkDevice device, const char *name) {
    static const struct entry feedback[] = {
        { "vkCmdBindTransformFeedbackBuffers", nothing }, { "vkCmdBeginTransformFeedback", nothing }, { "vkCmdEndTransformFeedback", nothing },
        { "vkCmdBeginQueryIndexed", nothing }, { "vkCmdEndQueryIndexed", nothing }, { "vkCmdDrawIndirectByteCount", nothing },
    };
    struct device *d = of(device);
    PFN_vkVoidFunction f = d->of_device(device, name);
    if (!f) return d->driver == KOSMICKRISP ? IN(feedback, name) : NULL;
    PFN_vkVoidFunction mine = ours(d->driver, name);
    return mine ? mine : f;
}
static PFN_vkVoidFunction look_up(int driver, VkInstance instance, const char *name) {
    static const struct entry direct3d12[] = { { "vkEnumerateDeviceExtensionProperties", extensions }, { "vkGetPhysicalDeviceProperties2", properties } };
    PFN_vkVoidFunction f = drivers[driver].of_instance(instance, name);
    // What Vulkan 1.1 took over from extensions is there for a program of Vulkan 1.0 too, as with Vulkan's own loader. Wine relies on it.
    char older[80];
    if (!f && instance && !strncmp(name, "vkGetPhysicalDevice", 19) && snprintf(older, sizeof older, "%sKHR", name) < (int)sizeof older) f = drivers[driver].of_instance(instance, older);
    if (!f) return instance && !strcmp(name, "vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR") ? (PFN_vkVoidFunction)no_matrices : NULL;
    PFN_vkVoidFunction mine = ours(driver, name);
    if (driver == KOSMICKRISP) for (int i = 0; i < SLOTS; i++) if (instances[i].instance == instance && instances[i].direct3d12 && IN(direct3d12, name)) return IN(direct3d12, name);
    return mine ? mine : f;
}
PFN_vkVoidFunction VKAPI_CALL vulkan_of_instance(VkInstance instance, const char *name) { return look_up(MOLTENVK, instance, name); }
static PFN_vkVoidFunction VKAPI_CALL kosmickrisp_of_instance(VkInstance instance, const char *name) { return look_up(KOSMICKRISP, instance, name); }

// Early, while the app may still load code that Apple did not sign (app/shell.m).
void vulkan_prepare(void (*log)(const char *, ...)) {
    if (@available(iOS 26, *)) {} else return;
    Dl_info here;
    if (![MTLCreateSystemDefaultDevice() supportsFamily:(MTLGPUFamily)5002 /* Metal 4 */] || !dladdr(vulkan_prepare, &here)) return;
    CFTimeInterval began = CFAbsoluteTimeGetCurrent();
    NSString *path = [[@(here.dli_fname) stringByDeletingLastPathComponent] stringByAppendingPathComponent:@"libvulkan_kosmickrisp.dylib"];
    NSString *(*own)(NSString *) = dlsym(RTLD_DEFAULT, "own_library");  // where it is a framework
    if (own && [NSFileManager.defaultManager fileExistsAtPath:own(@"libvulkan_kosmickrisp")]) path = own(@"libvulkan_kosmickrisp");
    void *(*view)(const char *, size_t *, bool *) = dlsym(RTLD_DEFAULT, "shell_view");
    if (view) view(path.fileSystemRepresentation, NULL, NULL);
    void *lib = dlopen(path.fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL);
    if (lib) drivers[KOSMICKRISP].of_instance = dlsym(lib, "vkGetInstanceProcAddr");
    log("windows: KosmicKrisp %s in %.0f ms%s%s", lib ? "loaded" : "FAILED", (CFAbsoluteTimeGetCurrent() - began) * 1000, lib ? "" : ": ", lib ? "" : dlerror());
}
__attribute__((visibility("default"))) bool windows_direct3d12(void) { return drivers[KOSMICKRISP].of_instance; }  // for app/Games.m
// Wine's (win32u, vulkan_ios.c)
void *madeira_vulkan_symbol(const char *name) {
    const char *wanted = getenv("DROIDDECK_VULKAN");  // for tests
    bool first = drivers[KOSMICKRISP].of_instance && !(wanted && !strcmp(wanted, "moltenvk"));
    return !strcmp(name, "vkGetInstanceProcAddr") ? first ? (void *)kosmickrisp_of_instance : (void *)vulkan_of_instance : !strcmp(name, "vkGetDeviceProcAddr") ? (void *)vulkan_of_device : NULL;
}

// When the program's threads are gone. Returns the object count, or -1 if a device may still be busy.
int vulkan_end(void) {
    int n = 0;
    bool left = false;
    for (int i = 0; i < SLOTS; i++) {
        VkDevice dev = devices[i].device;
        if (!dev) continue;
        // Work can wait for a signal that the program would have given. It is then left where it is, and so is its device.
        // Each device is asked: that one of them is lost says nothing of the others.
        dispatch_semaphore_t idle = dispatch_semaphore_create(0);
        PFN_vkDeviceWaitIdle wait = devices[i].DeviceWaitIdle;
        __block VkResult result;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ result = wait(dev); dispatch_semaphore_signal(idle); });
        if (dispatch_semaphore_wait(idle, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC))) {
            NSLog(@"vulkan: the graphics chip still waits for the program");
            left = true;
        } else if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) {
            NSLog(@"vulkan: the graphics chip could not be waited for (%d)", result);
            left = true;
        } else n += drop_device(&devices[i]);
    }
    if (left) return -1;  // what is left still uses the surfaces and its instance
    if (surfaces) {
        long count = CFDictionaryGetCount(surfaces);
        CFDictionaryApplyFunction(surfaces, release_surface, NULL);
        CFRelease(surfaces);
        surfaces = NULL;
        n += count;
    }
    for (int i = 0; i < SLOTS; i++) destroy_instance(instances[i].instance, NULL);
    return n;
}

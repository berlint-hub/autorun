#ifndef WINE_NX_LSFG_H
#define WINE_NX_LSFG_H

#include "lsfg_config.h"

#ifdef __cplusplus
extern "C" {
#endif

struct wine_nx_lsfg;
/* Whether the program's frames go through it: its setting on and its file there. */
int wine_nx_lsfg_wanted(void);
void wine_nx_lsfg_device_features(VkInstance instance, VkPhysicalDevice physical,
                                 VkPhysicalDeviceFeatures *features);
int wine_nx_lsfg_prepare_swapchain(VkInstance instance, VkPhysicalDevice physical,
                                   VkSwapchainCreateInfoKHR *info);
struct wine_nx_lsfg *wine_nx_lsfg_create(VkInstance instance, VkPhysicalDevice physical,
                                        VkDevice device, VkSwapchainKHR swapchain,
                                        const VkSwapchainCreateInfoKHR *info);
void wine_nx_lsfg_destroy(struct wine_nx_lsfg *state);
/* Draws what goes over every picture shown into the swapchain's image, after
 * wait and in the layout it is presented in; returns what to wait for then. */
typedef VkSemaphore (*wine_nx_lsfg_overlay)(void *context, uint32_t image, VkSemaphore wait);
/* 0 when the frame is left for the caller to present, nothing drawn over it. */
int wine_nx_lsfg_present(struct wine_nx_lsfg *state, VkQueue queue, unsigned int family,
                         int generate, const VkPresentInfoKHR *info, wine_nx_lsfg_overlay overlay,
                         void *context, VkResult *result);

#ifdef __cplusplus
}
#endif
#endif

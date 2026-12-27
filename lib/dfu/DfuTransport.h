#ifndef IB_DFU_TRANSPORT_H
#define IB_DFU_TRANSPORT_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize and enable the USB-C MCUmgr CDC-ACM transport on demand.
 *
 * @return 0 on success, or a negative `errno` code on failure.
 */
int ib_dfu_transport_enable(void);

/**
 * @brief Disable the USB-C MCUmgr CDC-ACM transport when leaving update mode.
 *
 * @return 0 on success, or a negative `errno` code on failure.
 */
int ib_dfu_transport_disable(void);

#ifdef __cplusplus
}
#endif

#endif // IB_DFU_TRANSPORT_H

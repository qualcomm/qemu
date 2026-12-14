# Default configuration for aarch64-softmmu

# We support all the 32 bit boards so need all their config
include ../arm-softmmu/default.mak

# QCT QTimer device, instantiated by qbox/qqvp on the aarch64 side
CONFIG_HEX_QTIMER=y

# sysbus UFS host controller, instantiated by the qbox ufs component
CONFIG_UFS_SYSBUS=y

# These are selected by default when TCG is enabled, uncomment them to
# keep out of the build.
# CONFIG_XLNX_ZYNQMP_ARM=n
# CONFIG_XLNX_VERSAL=n
# CONFIG_SBSA_REF=n
# CONFIG_NPCM8XX=n
CONFIG_VMAPPLE=n

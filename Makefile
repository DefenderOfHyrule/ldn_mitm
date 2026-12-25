LDN_MITM_VERSION        := 1.0.0
LDN_MITM_CONFIG_VERSION := 1.0.0
OVERLAY_VERSION         := 1.0.0

export LDN_MITM_VERSION LDN_MITM_CONFIG_VERSION OVERLAY_VERSION

KIPS := ldn_mitm
NROS := ldn_mitm-config

SUBFOLDERS := Atmosphere-libs/libstratosphere $(KIPS) $(NROS) overlay

TOPTARGETS := all clean

OUTDIR		:=	out
SD_ROOT     :=  $(OUTDIR)/sd
NRO_DIR     :=  $(SD_ROOT)/switch/ldn_mitm-config
TITLE_DIR   :=  $(SD_ROOT)/atmosphere/contents/4200000000000010
OVERLAY_DIR :=  $(SD_ROOT)/switch/.overlays

all: PACK

clean: $(SUBFOLDERS)
	@ rm -rf $(OUTDIR)
	@ if [ -d ldn_mitm_libnx ]; then $(MAKE) -C ldn_mitm_libnx clean; fi

$(SUBFOLDERS):
	$(MAKE) -C $@ $(filter all clean,$(MAKECMDGOALS))

$(KIPS): Atmosphere-libs/libstratosphere check-ams-compat

Atmosphere-libs/libstratosphere: check-ams-compat

#---------------------------------------------------------------------------------
#---------------------------------------------------------------------------------
AMS_COMPAT_CHECK ?= 1

check-ams-compat:
ifeq ($(filter clean,$(MAKECMDGOALS)),)
ifneq ($(AMS_COMPAT_CHECK),0)
	@ sh ldn_mitm/source/ams_compat/check.sh
endif
endif

#---------------------------------------------------------------------------------
PACK: $(SUBFOLDERS)
	@ mkdir -p $(NRO_DIR)
	@ mkdir -p $(TITLE_DIR)/flags
	@ mkdir -p $(OVERLAY_DIR)
	@ cp ldn_mitm-config/ldn_mitm-config.nro $(NRO_DIR)/ldn_mitm-config.nro
	@ cp ldn_mitm/ldn_mitm.nsp $(TITLE_DIR)/exefs.nsp
	@ cp overlay/overlay.ovl $(OVERLAY_DIR)/ldn_mitm-config.ovl
	@ cp ldn_mitm/res/toolbox.json $(TITLE_DIR)/toolbox.json
	@ touch $(TITLE_DIR)/flags/boot2.flag
#---------------------------------------------------------------------------------

#---------------------------------------------------------------------------------
#---------------------------------------------------------------------------------
LIBNX_SD_ROOT     := $(OUTDIR)/sd_libnx
LIBNX_TITLE_DIR   := $(LIBNX_SD_ROOT)/atmosphere/contents/4200000000000010
LIBNX_NRO_DIR     := $(LIBNX_SD_ROOT)/switch/ldn_mitm-config
LIBNX_OVERLAY_DIR := $(LIBNX_SD_ROOT)/switch/.overlays

libnx-sysmodule:
	$(MAKE) -C ldn_mitm_libnx

libnx: libnx-sysmodule $(NROS) overlay
	@ mkdir -p $(LIBNX_TITLE_DIR)/flags
	@ mkdir -p $(LIBNX_NRO_DIR)
	@ mkdir -p $(LIBNX_OVERLAY_DIR)
	@ cp ldn_mitm_libnx/build/ldn_mitm.nsp $(LIBNX_TITLE_DIR)/exefs.nsp
	@ cp ldn_mitm/res/toolbox.json $(LIBNX_TITLE_DIR)/toolbox.json
	@ touch $(LIBNX_TITLE_DIR)/flags/boot2.flag
	@ cp ldn_mitm-config/ldn_mitm-config.nro $(LIBNX_NRO_DIR)/ldn_mitm-config.nro
	@ cp overlay/overlay.ovl $(LIBNX_OVERLAY_DIR)/ldn_mitm-config.ovl
	@ echo "libnx-only build staged in $(LIBNX_SD_ROOT)"

.PHONY: $(TOPTARGETS) $(SUBFOLDERS) libnx libnx-sysmodule check-ams-compat

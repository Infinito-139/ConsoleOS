CONSOLEOS_FRONTEND_VERSION = 0.2.0
CONSOLEOS_FRONTEND_SITE = $(BR2_EXTERNAL_CONSOLEOS_PATH)/package/consoleos-frontend/src
CONSOLEOS_FRONTEND_SITE_METHOD = local
CONSOLEOS_FRONTEND_DEPENDENCIES = sdl2 mesa3d

define CONSOLEOS_FRONTEND_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -O2 -Wall -std=gnu11 \
		-I$(STAGING_DIR)/usr/include/SDL2 \
		$(@D)/main.c -o $(@D)/consoleos \
		$(TARGET_LDFLAGS) -lSDL2 -lGLESv2 -ldl -lm -lpthread
endef

define CONSOLEOS_FRONTEND_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/consoleos $(TARGET_DIR)/usr/bin/consoleos
endef

$(eval $(generic-package))

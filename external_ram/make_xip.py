# Rebuilds the few SDK objects that depend on "run code and constants from external RAM" and puts them into a copy of the libraries.
import subprocess,re,glob
import os
W=os.environ['WORK']+'/xip'; S=W+'/sdk'; I=os.environ['WORK']+'/idf/components'; T=os.environ['HOME']+'/.arduino15/packages/esp32/tools/esp-x32/2601/bin/xtensa-esp32s3-elf-'
M=S+'/qio_opi'
cfg=M+'/include/sdkconfig.h'; src=os.environ['HOME']+'/.arduino15/packages/esp32/tools/esp32s3-libs/3.3.11/qio_opi/include/sdkconfig.h'
t=open(src).read()
t=t.replace('#define CONFIG_SPIRAM_PRE_CONFIGURE_MEMORY_PROTECTION 1\n','')          # the gaps behind code and constants are not given to the heap
t=t.replace('#define CONFIG_SPIRAM 1\n','#define CONFIG_SPIRAM 1\n#define CONFIG_SPIRAM_XIP_FROM_PSRAM 1\n#define CONFIG_SPIRAM_FETCH_INSTRUCTIONS 1\n#define CONFIG_SPIRAM_RODATA 1\n')
assert 'CONFIG_SPIRAM_RODATA 1' in t; open(cfg,'w').write(t)
priv=[f'{I}/{d}' for d in ('esp_psram/include','esp_psram/xip_impl/include','esp_psram/device/include','esp_psram/esp32s3','esp_mm/include','spi_flash/include','spi_flash/include/spi_flash','spi_flash','spi_flash/esp32s3','esp_system/include','esp_system/port/include','esp_system/port/include/private','esp_system/port','esp_hw_support/include','esp_hw_support/port/include','esp_hw_support/port/esp32s3/private_include','esp_hw_support/port/esp32s3/include','esp_rom/include','esp_rom/esp32s3','esp_rom/esp32s3/include','bootloader_support/include','bootloader_support/private_include','bootloader_support/bootloader_flash/include','esp_app_format/include','hal/include','hal/esp32s3/include','hal/platform_port/include','soc/include','soc/esp32s3/include','soc/esp32s3/register','esp_driver_spi/include','app_trace/include','efuse/include','efuse/esp32s3/include','esp_partition/include','esp_app_format/include','esp_blockdev/include','newlib/priv_include','heap/include','log/include','esp_pm/include','esp_timer/include','xtensa/include','xtensa/esp32s3/include','xtensa/deprecated_include')]
jobs=[('libesp_psram.a','esp_psram/system_layer/esp_psram.c'),('libesp_psram.a','esp_psram/xip_impl/mmu_psram_flash.c'),('libspi_flash.a','spi_flash/spi_flash_os_func_app.c'),('libspi_flash.a','spi_flash/flash_mmap.c'),('libspi_flash.a','spi_flash/cache_utils.c'),('libesp_system.a','esp_system/port/cpu_start.c')]
os.makedirs(W+'/obj',exist_ok=True)
for lib,f in jobs:
    o=f'{W}/obj/{os.path.basename(f)}.obj'
    cmd=[T+'gcc','-c','@'+S+'/flags/c_flags','-Os','-w','-DESP_PLATFORM','-I'+M+'/include','@'+S+'/flags/defines','-iprefix',S+'/include/','@'+S+'/flags/includes']+[x for p in priv if os.path.isdir(p) for x in ('-idirafter',p)]+[f'{I}/{f}','-o',o]
    r=subprocess.run(cmd,capture_output=True,text=True)
    print(f, 'ok' if r.returncode==0 else r.stderr[:1500])
    if r.returncode==0: subprocess.run([T+'ar','r',f'{M}/{lib}',o],check=True)

set(MPP_ROOT "${MPP_SDK_PATH}/smp/a7_linux/source")
set(MPP_SAMPLE "${MPP_ROOT}/mpp/sample")

list(APPEND ADD_INCLUDE
    "src"
    "${MPP_ROOT}/out/include"
    "${MPP_SAMPLE}/common"
    "${MPP_SAMPLE}/svp/common"
    #"${MPP_SDK_PATH}/hi3516_test/main/src"
    "${PROJECT_PATH}/../apps/cv610_ev_board/refs/base_image/overlay/components/model_runtime/examples/PFLD/modelzoo/samples/opensource/opencv/include"
    )
list(APPEND ADD_PRIVATE_INCLUDE "")

append_srcs_dir(ADD_SRCS "src")
list(APPEND ADD_SRCS
    #"${MPP_SDK_PATH}/hi3516_test/main/src/app_motion.c"
    "${MPP_SAMPLE}/common/sample_comm_isp.c"
    "${MPP_SAMPLE}/common/sample_comm_sys.c"
    "${MPP_SAMPLE}/common/sample_comm_vi.c"
    "${MPP_SAMPLE}/common/sample_comm_vpss.c"
    "${MPP_SAMPLE}/common/sample_comm_venc.c"
    "${MPP_SAMPLE}/common/rtp_enc.c"
    "${MPP_SAMPLE}/common/rtsp_demo.c"
    "${MPP_SAMPLE}/common/rtsp_msg.c"
    "${MPP_SAMPLE}/common/stream_queue.c"
    "${MPP_SAMPLE}/common/utils.c"
    "${MPP_SAMPLE}/svp/common/sample_common_svp.c"
    "${MPP_SAMPLE}/svp/common/sample_common_ive.c"
    )

list(APPEND ADD_REQUIREMENTS pthread m dl stdc++)

list(APPEND ADD_STATIC_LIB
    "${PROJECT_PATH}/../apps/cv610_ev_board/refs/base_image/overlay/components/model_runtime/opencv/lib/libopencv_world.so.412"
    "${MPP_ROOT}/out/lib/libss_mpi.a"
    "${MPP_ROOT}/out/lib/libss_mpi_sysbind.a"
    "${MPP_ROOT}/out/lib/libss_mpi_sysmem.a"
    "${MPP_ROOT}/out/lib/libss_mpi_ae.a"
    "${MPP_ROOT}/out/lib/libss_mpi_isp.a"
    "${MPP_ROOT}/out/lib/libot_mpi_isp.a"
    "${MPP_ROOT}/out/lib/libss_mpi_awb.a"
    "${MPP_ROOT}/out/lib/libss_mpi_ive.a"
    "${MPP_ROOT}/out/lib/libss_ivs_md.a"
    "${MPP_ROOT}/out/lib/libdehaze.a"
    "${MPP_ROOT}/out/lib/libextend_stats.a"
    "${MPP_ROOT}/out/lib/libdrc.a"
    "${MPP_ROOT}/out/lib/libldci.a"
    "${MPP_ROOT}/out/lib/libbnr.a"
    "${MPP_ROOT}/out/lib/libcalcflicker.a"
    "${MPP_ROOT}/out/lib/libir_auto.a"
    "${MPP_ROOT}/out/lib/libacs.a"
    "${MPP_ROOT}/out/lib/libsns_sc4336p.a"
    "${MPP_ROOT}/out/lib/libsvp_acl.a"
    "${MPP_ROOT}/out/lib/libprotobuf-c.a"
    "${MPP_ROOT}/out/lib/libot_osal.a"
    "${MPP_ROOT}/out/lib/libss_mpi_km.a"
    "${MPP_ROOT}/out/lib/libss_mpi_cipher.a"
    "${MPP_ROOT}/out/lib/libss_mpi_sysmem.a"
    "${MPP_ROOT}/out/lib/libsecurec.a"
    )

list(APPEND ADD_DEFINITIONS
    "-D_GNU_SOURCE"
    "-D__LINUX__"
    "-DSENSOR0_TYPE=SC4336P_MIPI_4M_30FPS_10BIT"
    "-DSENSOR1_TYPE=SC4336P_MIPI_4M_30FPS_10BIT"
    "-DSC4336P_MIPI_4M_30FPS_10BIT_SELECT=y"
    "-DSC4336P_MIPI_2M_30FPS_10BIT_SELECT=y"
    "-DBOARD_TYPE=DMEB_QFN"
    "-DAPP_DETECT_WIDTH=640"
    "-DAPP_DETECT_HEIGHT=640"
    "-DAPP_USE_APP_DETECT_API"
    "-DAPP_DISABLE_MOTION_DETECT"
    )

register_component()

file(COPY "${PROJECT_PATH}/data"
    DESTINATION "${CMAKE_BINARY_DIR}")

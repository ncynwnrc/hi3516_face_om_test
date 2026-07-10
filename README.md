## 目录

- [功能](#功能)
- [工程管理](#工程管理)
- [关键参数](#关键参数)
- [依赖](#依赖)
- [编译](#编译)
- [部署](#部署)
- [运行](#运行)
- [人脸注册](#人脸注册)
- [日志](#日志)
- [常见问题](#常见问题)

# hi3516_face_om_test

Hi3516CV610 摄像头人脸检测、OM 人脸识别、RTSP 推流和 AP 人脸注册示例工程。

本工程使用 SC4336P 摄像头采集画面，通过 VI/VPSS/VENC 建立视频链路；检测识别部分使用项目中的 OM 模型，输出 H.264 RTSP 视频流，并通过 AP 注册页面上传人脸图片、生成本地特征文件。

## 功能

- SC4336P MIPI 摄像头采集。
- VI / VPSS / VENC 视频链路。
- H.264 RTSP 推流。
- OM 人脸检测。
- OM 人脸特征提取。
- 本地 `/data/face/*.bin` 特征库识别。
- 视频画面叠加人脸框。
- AP 注册页面上传人脸图片。
- 上传图片生成 `/data/face/<user_id>.bin` 特征文件。

当前 RTSP 地址：

```text
rtsp://<board-ip>:8554/live.h264
```

当前 AP 注册入口：

```text
SSID: Hi3516-Setup
URL : http://192.168.4.1/
```

## 工程管理

项目构建入口：

```text
project.py
```

工程框架路径：

```text
/path/to/your/c_cpp_project_framework
```

也可以通过环境变量指定：

```text
MY_SDK_PATH
MY_MPP_SDK_PATH
CUSTOM_COMPONENTS_PATH
```

主要目录：

```text
main/        主程序组件
main/src/    摄像头、检测识别、注册服务源码
portal/      独立 AP portal 示例
data/model/  OM 模型文件
package/     打包目录
build/       构建输出目录
```

项目配置文件：

```text
config_defaults.mk
.config.mk
```

## 关键参数

### 视频

```text
Sensor    : SC4336P_MIPI_4M_30FPS_10BIT
Input     : 2560x1440
RTSP      : 640x360 @ 30fps
Detect    : 640x640 @ 5fps
RTSP port : 8554
RTSP path : /live.h264
```

### 模型

项目内模型文件：

```text
data/model/det_500m_640x640.om
data/model/w600k_mbf.om
```

板端模型路径固定为：

```text
/data/model/det_500m_640x640.om
/data/model/w600k_mbf.om
```

代码中对应：

```c
#define APP_DET_MODEL_PATH "/data/model/det_500m_640x640.om"
#define APP_REC_MODEL_PATH "/data/model/w600k_mbf.om"
```

模型用途：

```text
det_500m_640x640.om : 人脸检测，输入 1x3x640x640
w600k_mbf.om        : 人脸特征提取，输入 1x3x112x112，输出 512 维特征
```

### 识别

```text
Detect threshold    : 0.45
NMS threshold       : 0.40
Recognize threshold : 0.45
Max faces per frame : 8
Max registered users: 50
```

### 注册

```text
AP interface : wlan0
AP SSID      : Hi3516-Setup
AP IP        : 192.168.4.1
HTTP port    : 80 / 8080
DHCP port    : 67
DNS port     : 53
Default user : user_001
```

注册数据路径：

```text
/data/register_faces/<user_id>/
/data/face/<user_id>.bin
/tmp/face_register_request
/tmp/face_reload_request
```

## 依赖

### 编译依赖

需要 Hi3516CV610 SDK 中的 MPP 头文件、sample common 源码和静态库，主要包括：

- VI / VPSS / VENC / ISP / VB / SYS。
- SC4336P sensor 库。
- RTSP sample common 源码。
- SVP ACL 头文件和库。
- OpenCV 运行库。

当前工具链前缀：

```text
arm-v01c02-linux-musleabi-
```

### 板端运行依赖

板端需要具备：

- SC4336P 摄像头和 MPP 视频链路运行环境。
- SVP ACL / NPU 运行环境。
- H.264 编码运行环境。
- AP 注册流程使用的 `wlan0` 网络接口。
- `/data/model/` 模型目录。
- `/data/face/` 和 `/data/register_faces/` 注册数据目录。

## 编译

```sh
cd /home/zbx16/hi_aiot_solution/hi3516_face_om_test
python project.py build
```

CMake 或源码列表调整后：

```sh
python project.py rebuild
```

成功后会生成：

```text
build/hi3516_face_om_test
build/main/libmain.a
build/data/model/det_500m_640x640.om
build/data/model/w600k_mbf.om
```

## 部署

板端运行至少需要这些项目文件：

```text
build/hi3516_face_om_test
data/model/det_500m_640x640.om
data/model/w600k_mbf.om
libopencv_world.so.412
```

模型需要放到板端固定路径：

```text
/data/model/det_500m_640x640.om
/data/model/w600k_mbf.om
```

注册流程使用：

```text
/data/register_faces
/data/face
```

其中人脸特征文件格式为：

```text
/data/face/<user_id>.bin
```

## 运行

板端执行：

```sh
./hi3516_face_om_test
```

程序启动后会打印：

```text
hi3516 face om camera detector
```

RTSP 启动后会打印：

```text
RTSP stream ready: rtsp://<board-ip>:8554/live.h264
```

检测识别日志示例：

```text
om-face: count=1 best=(x1,y1,x2,y2) score=...
face-id: <user_id|unknown> similarity=... threshold=0.45
```

## 人脸注册

程序启动时会同时启动 AP 注册服务。

连接：

```text
SSID: Hi3516-Setup
URL : http://192.168.4.1/
```

页面上传图片后的处理流程：

1. 图片保存到 `/data/register_faces/<user_id>/`。
2. 写入 `/tmp/face_register_request`。
3. 检测线程读取注册请求。
4. `app_register.cpp` 调用检测和识别模型。
5. 生成 `/data/face/<user_id>.bin`。
6. 检测线程重新加载本地特征库。

删除用户时会处理：

```text
/data/face/<user_id>.bin
/data/register_faces/<user_id>/
/tmp/face_reload_request
```

## 日志

### 模型加载

```text
om: loaded /data/model/det_500m_640x640.om
om: loaded /data/model/w600k_mbf.om
om detector started: /data/model/det_500m_640x640.om input=640x640
face recognizer ready: model=/data/model/w600k_mbf.om users=<n> threshold=0.45
```

### 特征库

```text
face: loaded registered feature: ...
face: loaded <n> registered user(s)
```

### 检测识别

```text
om-face: count=1 best=(x1,y1,x2,y2) score=...
face-id: <user_id|unknown> similarity=... threshold=0.45
```

### AP 注册

```text
[portal] child process started pid=...
[portal] captive portal ready: http://192.168.4.1/ or http://192.168.4.1:8080/ ssid=Hi3516-Setup open
[portal] register request queued: user=<user_id> /tmp/face_register_request
register: request detected, dir=... feature=...
face: reload request detected.
```

## 常见问题

### 模型路径确认

模型读取路径固定为：

```text
/data/model/det_500m_640x640.om
/data/model/w600k_mbf.om
```

相关日志：

```text
om: open model failed /data/model/det_500m_640x640.om
```

### 注册数据确认

注册后应生成：

```text
/data/face/<user_id>.bin
```

相关日志：

```text
face: loaded registered feature: ...
face: loaded <n> registered user(s)
```

### RTSP 地址确认

程序打印以下日志后，RTSP 地址为：

```text
RTSP stream ready: rtsp://<board-ip>:8554/live.h264
```

### AP 注册入口确认

AP 注册服务日志：

```text
[portal] captive portal ready: http://192.168.4.1/ or http://192.168.4.1:8080/ ssid=Hi3516-Setup open
```

#include "app_register.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>

#include <opencv2/opencv.hpp>

#include "svp_acl.h"
#include "svp_acl_mdl.h"
#include "svp_acl_rt.h"

#define APP_DEVICE_ID 0
#define APP_DET_MODEL_PATH "/data/model/det_500m_640x640.om"
#define APP_REC_MODEL_PATH "/data/model/w600k_mbf.om"
#define APP_DET_WIDTH 640
#define APP_DET_HEIGHT 640
#define APP_REC_WIDTH 112
#define APP_REC_HEIGHT 112
#define APP_REC_DIM 512
#define APP_DET_THRESHOLD 0.45f
#define APP_NMS_THRESHOLD 0.40f
#define APP_MAX_CANDIDATES 128

struct TensorBuf {
    void *data = nullptr;
    size_t size = 0;
    size_t stride = 0;
    svp_acl_data_buffer *buffer = nullptr;
};

struct OmModel {
    int loaded = 0;
    unsigned int model_id = 0;
    void *model_mem = nullptr;
    size_t model_size = 0;
    svp_acl_mdl_desc *desc = nullptr;
    svp_acl_mdl_dataset *input = nullptr;
    svp_acl_mdl_dataset *output = nullptr;
    std::vector<TensorBuf> inputs;
    std::vector<TensorBuf> outputs;
};

struct FaceBox {
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    float score = 0.0f;
    float kps[10] = {0};
};

static int add_buffer(svp_acl_mdl_dataset *dataset, TensorBuf &tensor, size_t size, size_t stride)
{
    tensor.size = size;
    tensor.stride = stride;
    if (svp_acl_rt_malloc_cached(&tensor.data, size, SVP_ACL_MEM_MALLOC_NORMAL_ONLY) != SVP_ACL_SUCCESS) {
        std::printf("register: malloc buffer failed size=%zu\n", size);
        return -1;
    }
    std::memset(tensor.data, 0, size);
    (void)svp_acl_rt_mem_flush(tensor.data, size);
    tensor.buffer = svp_acl_create_data_buffer(tensor.data, size, stride);
    if (tensor.buffer == nullptr) {
        return -1;
    }
    if (svp_acl_mdl_add_dataset_buffer(dataset, tensor.buffer) != SVP_ACL_SUCCESS) {
        return -1;
    }
    return 0;
}

static int create_buffers(OmModel &model)
{
    size_t input_count = svp_acl_mdl_get_num_inputs(model.desc);
    size_t output_count = svp_acl_mdl_get_num_outputs(model.desc);
    model.input = svp_acl_mdl_create_dataset();
    model.output = svp_acl_mdl_create_dataset();
    if (model.input == nullptr || model.output == nullptr) {
        return -1;
    }
    model.inputs.resize(input_count);
    model.outputs.resize(output_count);
    for (size_t i = 0; i < input_count; i++) {
        size_t size = svp_acl_mdl_get_input_size_by_index(model.desc, i);
        size_t stride = svp_acl_mdl_get_input_default_stride(model.desc, i);
        if (add_buffer(model.input, model.inputs[i], size, stride) != 0) {
            return -1;
        }
    }
    for (size_t i = 0; i < output_count; i++) {
        size_t size = svp_acl_mdl_get_output_size_by_index(model.desc, i);
        size_t stride = svp_acl_mdl_get_output_default_stride(model.desc, i);
        if (add_buffer(model.output, model.outputs[i], size, stride) != 0) {
            return -1;
        }
    }
    return 0;
}

static int load_model(const char *path, OmModel &model)
{
    FILE *fp = std::fopen(path, "rb");
    if (fp == nullptr) {
        std::printf("register: open model failed: %s\n", path);
        return -1;
    }
    std::fseek(fp, 0L, SEEK_END);
    model.model_size = (size_t)std::ftell(fp);
    std::fseek(fp, 0L, SEEK_SET);
    if (svp_acl_rt_malloc_cached(&model.model_mem, model.model_size, SVP_ACL_MEM_MALLOC_NORMAL_ONLY) !=
        SVP_ACL_SUCCESS) {
        std::fclose(fp);
        return -1;
    }
    if (std::fread(model.model_mem, model.model_size, 1, fp) != 1) {
        std::fclose(fp);
        return -1;
    }
    std::fclose(fp);
    (void)svp_acl_rt_mem_flush(model.model_mem, model.model_size);
    if (svp_acl_mdl_load_from_mem(model.model_mem, model.model_size, &model.model_id) != SVP_ACL_SUCCESS) {
        std::printf("register: load model failed: %s\n", path);
        return -1;
    }
    model.loaded = 1;
    model.desc = svp_acl_mdl_create_desc();
    if (model.desc == nullptr || svp_acl_mdl_get_desc(model.desc, model.model_id) != SVP_ACL_SUCCESS) {
        return -1;
    }
    std::printf("register: loaded model %s\n", path);
    return create_buffers(model);
}

static void unload_model(OmModel &model)
{
    for (auto &buf : model.inputs) {
        if (buf.buffer != nullptr) {
            (void)svp_acl_destroy_data_buffer(buf.buffer);
        }
        if (buf.data != nullptr) {
            (void)svp_acl_rt_free(buf.data);
        }
    }
    for (auto &buf : model.outputs) {
        if (buf.buffer != nullptr) {
            (void)svp_acl_destroy_data_buffer(buf.buffer);
        }
        if (buf.data != nullptr) {
            (void)svp_acl_rt_free(buf.data);
        }
    }
    if (model.input != nullptr) {
        (void)svp_acl_mdl_destroy_dataset(model.input);
    }
    if (model.output != nullptr) {
        (void)svp_acl_mdl_destroy_dataset(model.output);
    }
    if (model.desc != nullptr) {
        (void)svp_acl_mdl_destroy_desc(model.desc);
    }
    if (model.loaded) {
        (void)svp_acl_mdl_unload(model.model_id);
    }
    if (model.model_mem != nullptr) {
        (void)svp_acl_rt_free(model.model_mem);
    }
}

static float normalize_feature(float *feature, size_t dim)
{
    float norm = 0.0f;
    for (size_t i = 0; i < dim; i++) {
        norm += feature[i] * feature[i];
    }
    norm = std::sqrt(norm);
    if (norm < 1e-6f) {
        return 0.0f;
    }
    for (size_t i = 0; i < dim; i++) {
        feature[i] /= norm;
    }
    return norm;
}

static void image_to_det_input(const cv::Mat &bgr, float *input)
{
    cv::Mat resized;
    const size_t plane = APP_DET_WIDTH * APP_DET_HEIGHT;
    cv::resize(bgr, resized, cv::Size(APP_DET_WIDTH, APP_DET_HEIGHT));
    for (int y = 0; y < APP_DET_HEIGHT; y++) {
        const cv::Vec3b *row = resized.ptr<cv::Vec3b>(y);
        for (int x = 0; x < APP_DET_WIDTH; x++) {
            size_t idx = (size_t)y * APP_DET_WIDTH + x;
            unsigned char b = row[x][0];
            unsigned char g = row[x][1];
            unsigned char r = row[x][2];
            input[idx] = ((float)r - 127.5f) / 128.0f;
            input[plane + idx] = ((float)g - 127.5f) / 128.0f;
            input[plane * 2 + idx] = ((float)b - 127.5f) / 128.0f;
        }
    }
}

static float iou(const FaceBox &a, const FaceBox &b)
{
    float xx1 = std::max(a.x1, b.x1);
    float yy1 = std::max(a.y1, b.y1);
    float xx2 = std::min(a.x2, b.x2);
    float yy2 = std::min(a.y2, b.y2);
    float w = std::max(0.0f, xx2 - xx1);
    float h = std::max(0.0f, yy2 - yy1);
    float inter = w * h;
    float area_a = std::max(0.0f, a.x2 - a.x1) * std::max(0.0f, a.y2 - a.y1);
    float area_b = std::max(0.0f, b.x2 - b.x1) * std::max(0.0f, b.y2 - b.y1);
    return inter / (area_a + area_b - inter + 1e-6f);
}

static void add_candidate(std::vector<FaceBox> &boxes, const FaceBox &box)
{
    if (boxes.size() < APP_MAX_CANDIDATES) {
        boxes.push_back(box);
        return;
    }
    auto worst = std::min_element(boxes.begin(), boxes.end(),
        [](const FaceBox &a, const FaceBox &b) { return a.score < b.score; });
    if (worst != boxes.end() && box.score > worst->score) {
        *worst = box;
    }
}

static void decode_branch(const OmModel &model, int out_base, int stride, std::vector<FaceBox> &boxes)
{
    const float *scores = (const float *)model.outputs[out_base].data;
    const float *bbox = (const float *)model.outputs[out_base + 1].data;
    const float *kps = (const float *)model.outputs[out_base + 2].data;
    int kps_row_stride = (int)(model.outputs[out_base + 2].stride / sizeof(float));
    int feat_w = APP_DET_WIDTH / stride;
    int feat_h = APP_DET_HEIGHT / stride;
    int anchors = 2;

    for (int y = 0; y < feat_h; y++) {
        for (int x = 0; x < feat_w; x++) {
            for (int a = 0; a < anchors; a++) {
                int idx = (y * feat_w + x) * anchors + a;
                float score = scores[idx * 4];
                if (score < APP_DET_THRESHOLD) {
                    continue;
                }
                const float *d = bbox + idx * 4;
                const float *kp = kps + idx * kps_row_stride;
                float cx = (float)x * stride;
                float cy = (float)y * stride;
                FaceBox box;
                box.x1 = std::max(0.0f, cx - d[0] * stride);
                box.y1 = std::max(0.0f, cy - d[1] * stride);
                box.x2 = std::min((float)(APP_DET_WIDTH - 1), cx + d[2] * stride);
                box.y2 = std::min((float)(APP_DET_HEIGHT - 1), cy + d[3] * stride);
                box.score = score;
                for (int p = 0; p < 5; p++) {
                    box.kps[p * 2] = std::min((float)(APP_DET_WIDTH - 1),
                        std::max(0.0f, cx + kp[p * 2] * stride));
                    box.kps[p * 2 + 1] = std::min((float)(APP_DET_HEIGHT - 1),
                        std::max(0.0f, cy + kp[p * 2 + 1] * stride));
                }
                if (box.x2 > box.x1 && box.y2 > box.y1) {
                    add_candidate(boxes, box);
                }
            }
        }
    }
}

static std::vector<FaceBox> postprocess(const OmModel &det)
{
    std::vector<FaceBox> candidates;
    std::vector<FaceBox> faces;
    decode_branch(det, 0, 32, candidates);
    decode_branch(det, 3, 16, candidates);
    decode_branch(det, 6, 8, candidates);

    while (!candidates.empty() && faces.size() < 8) {
        auto best = std::max_element(candidates.begin(), candidates.end(),
            [](const FaceBox &a, const FaceBox &b) { return a.score < b.score; });
        FaceBox picked = *best;
        faces.push_back(picked);
        std::vector<FaceBox> kept;
        for (const auto &box : candidates) {
            if (&box == &(*best)) {
                continue;
            }
            if (iou(box, picked) <= APP_NMS_THRESHOLD) {
                kept.push_back(box);
            }
        }
        candidates.swap(kept);
    }
    return faces;
}

static int solve_4x4(float a[4][5], float x[4])
{
    for (int i = 0; i < 4; i++) {
        int pivot = i;
        float max_val = std::fabs(a[i][i]);
        for (int j = i + 1; j < 4; j++) {
            float v = std::fabs(a[j][i]);
            if (v > max_val) {
                max_val = v;
                pivot = j;
            }
        }
        if (max_val < 1e-6f) {
            return -1;
        }
        if (pivot != i) {
            for (int k = i; k < 5; k++) {
                std::swap(a[i][k], a[pivot][k]);
            }
        }
        float div = a[i][i];
        for (int k = i; k < 5; k++) {
            a[i][k] /= div;
        }
        for (int j = 0; j < 4; j++) {
            if (j == i) {
                continue;
            }
            float factor = a[j][i];
            for (int k = i; k < 5; k++) {
                a[j][k] -= factor * a[i][k];
            }
        }
    }
    for (int i = 0; i < 4; i++) {
        x[i] = a[i][4];
    }
    return 0;
}

static int estimate_dst_to_src(const float src[10], float affine[4])
{
    static const float dst[10] = {
        38.2946f, 51.6963f, 73.5318f, 51.5014f, 56.0252f, 71.7366f,
        41.5493f, 92.3655f, 70.7299f, 92.2041f
    };
    float normal[4][5] = {{0}};
    for (int i = 0; i < 5; i++) {
        float dx = dst[i * 2];
        float dy = dst[i * 2 + 1];
        float row_x[4] = {dx, -dy, 1.0f, 0.0f};
        float row_y[4] = {dy, dx, 0.0f, 1.0f};
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 4; c++) {
                normal[r][c] += row_x[r] * row_x[c] + row_y[r] * row_y[c];
            }
            normal[r][4] += row_x[r] * src[i * 2] + row_y[r] * src[i * 2 + 1];
        }
    }
    return solve_4x4(normal, affine);
}

static cv::Vec3b get_pixel(const cv::Mat &img, float fx, float fy)
{
    int x = (int)(fx + 0.5f);
    int y = (int)(fy + 0.5f);
    x = std::max(0, std::min(img.cols - 1, x));
    y = std::max(0, std::min(img.rows - 1, y));
    return img.at<cv::Vec3b>(y, x);
}

static void face_to_rec_input(const cv::Mat &resized_bgr, const FaceBox &face, float *input)
{
    float affine[4];
    int use_affine = (estimate_dst_to_src(face.kps, affine) == 0);
    size_t plane = APP_REC_WIDTH * APP_REC_HEIGHT;

    for (int y = 0; y < APP_REC_HEIGHT; y++) {
        for (int x = 0; x < APP_REC_WIDTH; x++) {
            float sx;
            float sy;
            if (use_affine) {
                sx = affine[0] * x - affine[1] * y + affine[2];
                sy = affine[1] * x + affine[0] * y + affine[3];
            } else {
                sx = face.x1 + (face.x2 - face.x1) * x / (float)(APP_REC_WIDTH - 1);
                sy = face.y1 + (face.y2 - face.y1) * y / (float)(APP_REC_HEIGHT - 1);
            }
            cv::Vec3b pix = get_pixel(resized_bgr, sx, sy);
            size_t idx = (size_t)y * APP_REC_WIDTH + x;
            float b = pix[0];
            float g = pix[1];
            float r = pix[2];
            input[idx] = (r - 127.5f) / 127.5f;
            input[plane + idx] = (g - 127.5f) / 127.5f;
            input[plane * 2 + idx] = (b - 127.5f) / 127.5f;
        }
    }
}

static int extract_feature_from_image(OmModel &det, OmModel &rec, const std::string &path, float feature[APP_REC_DIM])
{
    struct stat st;
    int flags = cv::IMREAD_COLOR;

    if (stat(path.c_str(), &st) == 0 && st.st_size > 1024 * 1024) {
        flags = cv::IMREAD_REDUCED_COLOR_4;
    }

    cv::Mat img = cv::imread(path, flags);
    if (img.empty()) {
        img = cv::imread(path, cv::IMREAD_REDUCED_COLOR_8);
        if (img.empty()) {
            std::printf("register: read image failed: %s\n", path.c_str());
            return -1;
        }
    }
    std::printf("register: image %s decoded=%dx%d\n", path.c_str(), img.cols, img.rows);
    cv::Mat resized;
    cv::resize(img, resized, cv::Size(APP_DET_WIDTH, APP_DET_HEIGHT));
    image_to_det_input(img, (float *)det.inputs[0].data);
    (void)svp_acl_rt_mem_flush(det.inputs[0].data, det.inputs[0].size);
    if (svp_acl_mdl_execute(det.model_id, det.input, det.output) != SVP_ACL_SUCCESS) {
        std::printf("register: detector execute failed: %s\n", path.c_str());
        return -1;
    }
    for (auto &out : det.outputs) {
        (void)svp_acl_rt_mem_invalidate(out.data, out.size);
    }
    std::vector<FaceBox> faces = postprocess(det);
    if (faces.empty()) {
        std::printf("register: no face detected: %s\n", path.c_str());
        return -1;
    }
    auto best = std::max_element(faces.begin(), faces.end(), [](const FaceBox &a, const FaceBox &b) {
        return (a.x2 - a.x1) * (a.y2 - a.y1) < (b.x2 - b.x1) * (b.y2 - b.y1);
    });
    face_to_rec_input(resized, *best, (float *)rec.inputs[0].data);
    (void)svp_acl_rt_mem_flush(rec.inputs[0].data, rec.inputs[0].size);
    if (svp_acl_mdl_execute(rec.model_id, rec.input, rec.output) != SVP_ACL_SUCCESS) {
        std::printf("register: recognizer execute failed: %s\n", path.c_str());
        return -1;
    }
    (void)svp_acl_rt_mem_invalidate(rec.outputs[0].data, rec.outputs[0].size);
    std::memcpy(feature, rec.outputs[0].data, sizeof(float) * APP_REC_DIM);
    if (normalize_feature(feature, APP_REC_DIM) <= 0.0f) {
        return -1;
    }
    std::printf("register: ok %s faces=%zu score=%.3f\n", path.c_str(), faces.size(), best->score);
    return 0;
}

static int has_image_suffix(const char *name)
{
    std::string s(name);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s.size() > 4 &&
        (s.rfind(".jpg") == s.size() - 4 || s.rfind(".png") == s.size() - 4 ||
            s.rfind(".jpeg") == s.size() - 5);
}

static std::vector<std::string> list_images(const char *dir)
{
    std::vector<std::string> paths;
    DIR *dp = opendir(dir);
    if (dp == nullptr) {
        std::printf("register: open image dir failed: %s\n", dir);
        return paths;
    }
    struct dirent *ent;
    while ((ent = readdir(dp)) != nullptr) {
        if (!has_image_suffix(ent->d_name)) {
            continue;
        }
        std::string path = std::string(dir) + "/" + ent->d_name;
        paths.push_back(path);
    }
    closedir(dp);
    std::sort(paths.begin(), paths.end());
    return paths;
}

static int write_feature(const char *path, const float feature[APP_REC_DIM])
{
    (void)mkdir("/data", 0755);
    (void)mkdir("/data/face", 0755);
    FILE *fp = std::fopen(path, "wb");
    if (fp == nullptr) {
        std::printf("register: open output failed: %s\n", path);
        return -1;
    }
    size_t n = std::fwrite(feature, sizeof(float), APP_REC_DIM, fp);
    std::fclose(fp);
    if (n != APP_REC_DIM) {
        std::printf("register: write output failed: %s\n", path);
        return -1;
    }
    std::printf("register: saved feature: %s\n", path);
    return 0;
}

extern "C" int app_register_user_from_images(const char *image_dir, const char *feature_path)
{
    svp_acl_rt_context context = nullptr;
    OmModel det;
    OmModel rec;
    float mean[APP_REC_DIM] = {0};
    int ok_count = 0;
    int ret_code = -1;
    std::vector<std::string> images = list_images(image_dir);

    if (images.empty()) {
        std::printf("register: no images in %s\n", image_dir);
        return -1;
    }
    std::printf("register: start, images=%zu\n", images.size());
    if (svp_acl_init(nullptr) != SVP_ACL_SUCCESS) {
        std::printf("register: svp_acl_init failed\n");
        return -1;
    }
    if (svp_acl_rt_set_device(APP_DEVICE_ID) != SVP_ACL_SUCCESS ||
        svp_acl_rt_create_context(&context, APP_DEVICE_ID) != SVP_ACL_SUCCESS ||
        svp_acl_rt_set_current_context(context) != SVP_ACL_SUCCESS) {
        std::printf("register: create npu context failed\n");
        goto cleanup;
    }
    if (load_model(APP_DET_MODEL_PATH, det) != 0 || load_model(APP_REC_MODEL_PATH, rec) != 0) {
        goto cleanup;
    }
    for (const auto &path : images) {
        float feat[APP_REC_DIM];
        if (extract_feature_from_image(det, rec, path, feat) == 0) {
            for (int i = 0; i < APP_REC_DIM; i++) {
                mean[i] += feat[i];
            }
            ok_count++;
        }
    }
    if (ok_count <= 0) {
        std::printf("register: failed, no valid face image\n");
        goto cleanup;
    }
    for (int i = 0; i < APP_REC_DIM; i++) {
        mean[i] /= (float)ok_count;
    }
    if (normalize_feature(mean, APP_REC_DIM) <= 0.0f) {
        goto cleanup;
    }
    if (write_feature(feature_path, mean) == 0) {
        std::printf("register: done, valid=%d failed=%zu\n", ok_count, images.size() - (size_t)ok_count);
        ret_code = 0;
    }

cleanup:
    unload_model(rec);
    unload_model(det);
    if (context != nullptr) {
        (void)svp_acl_rt_destroy_context(context);
    }
    (void)svp_acl_rt_reset_device(APP_DEVICE_ID);
    (void)svp_acl_finalize();
    return ret_code;
}

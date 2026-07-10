#include "app_detect.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>

#include "ss_mpi_sys.h"
#include "svp_acl.h"
#include "svp_acl_mdl.h"
#include "svp_acl_rt.h"

#define APP_DEVICE_ID 0
#define APP_DET_MODEL_PATH "/data/model/det_500m_640x640.om"
#define APP_REC_MODEL_PATH "/data/model/w600k_mbf.om"
#define APP_FACE_FEATURE_DIR "/data/face"
#define APP_DET_WIDTH 640
#define APP_DET_HEIGHT 640
#define APP_REC_WIDTH 112
#define APP_REC_HEIGHT 112
#define APP_REC_DIM 512
#define APP_DET_THRESHOLD 0.45f
#define APP_REC_THRESHOLD 0.45f
#define APP_NMS_THRESHOLD 0.40f
#define APP_MAX_CANDIDATES 128
#define APP_MAX_FACES 8
#define APP_MAX_USERS 50
#define APP_USER_NAME_LEN 64

typedef struct {
    void *data;
    size_t size;
    size_t stride;
    svp_acl_data_buffer *buffer;
} app_tensor_buf;

typedef struct {
    int loaded;
    unsigned int model_id;
    void *model_mem;
    size_t model_size;
    svp_acl_mdl_desc *desc;
    svp_acl_mdl_dataset *input;
    svp_acl_mdl_dataset *output;
    app_tensor_buf *input_bufs;
    app_tensor_buf *output_bufs;
    size_t input_count;
    size_t output_count;
} app_model;

typedef struct {
    float x1;
    float y1;
    float x2;
    float y2;
    float score;
    float kps[10];
} app_face_box;

typedef struct {
    char name[APP_USER_NAME_LEN];
    float feature[APP_REC_DIM];
    time_t mtime;
} app_user_feature;

typedef struct {
    int started;
    int rec_ready;
    svp_acl_rt_context context;
    app_model det;
    app_model rec;
    app_user_feature users[APP_MAX_USERS];
    size_t user_count;
} app_om_detector;

static app_om_detector g_detector;

static int app_add_buffer(svp_acl_mdl_dataset *dataset, app_tensor_buf *tensor, size_t size, size_t stride)
{
    svp_acl_error ret;

    tensor->size = size;
    tensor->stride = stride;
    ret = svp_acl_rt_malloc_cached(&tensor->data, size, SVP_ACL_MEM_MALLOC_NORMAL_ONLY);
    if (ret != SVP_ACL_SUCCESS) {
        printf("om: malloc buffer failed size=%zu ret=%d\n", size, ret);
        return -1;
    }
    memset(tensor->data, 0, size);
    (void)svp_acl_rt_mem_flush(tensor->data, size);

    tensor->buffer = svp_acl_create_data_buffer(tensor->data, size, stride);
    if (tensor->buffer == NULL) {
        printf("om: create data buffer failed\n");
        return -1;
    }
    ret = svp_acl_mdl_add_dataset_buffer(dataset, tensor->buffer);
    if (ret != SVP_ACL_SUCCESS) {
        printf("om: add dataset buffer failed ret=%d\n", ret);
        return -1;
    }
    return 0;
}

static int app_create_buffers(app_model *model)
{
    size_t i;

    model->input_count = svp_acl_mdl_get_num_inputs(model->desc);
    model->output_count = svp_acl_mdl_get_num_outputs(model->desc);
    model->input = svp_acl_mdl_create_dataset();
    model->output = svp_acl_mdl_create_dataset();
    if (model->input == NULL || model->output == NULL) {
        return -1;
    }
    model->input_bufs = calloc(model->input_count, sizeof(app_tensor_buf));
    model->output_bufs = calloc(model->output_count, sizeof(app_tensor_buf));
    if (model->input_bufs == NULL || model->output_bufs == NULL) {
        return -1;
    }
    for (i = 0; i < model->input_count; i++) {
        size_t size = svp_acl_mdl_get_input_size_by_index(model->desc, i);
        size_t stride = svp_acl_mdl_get_input_default_stride(model->desc, i);
        if (app_add_buffer(model->input, &model->input_bufs[i], size, stride) != 0) {
            return -1;
        }
        printf("om: input[%zu] size=%zu stride=%zu\n", i, size, stride);
    }
    for (i = 0; i < model->output_count; i++) {
        size_t size = svp_acl_mdl_get_output_size_by_index(model->desc, i);
        size_t stride = svp_acl_mdl_get_output_default_stride(model->desc, i);
        if (app_add_buffer(model->output, &model->output_bufs[i], size, stride) != 0) {
            return -1;
        }
        printf("om: output[%zu] size=%zu stride=%zu\n", i, size, stride);
    }
    return 0;
}

static int app_load_model(const char *path, app_model *model)
{
    FILE *fp;
    svp_acl_error ret;

    memset(model, 0, sizeof(*model));
    fp = fopen(path, "rb");
    if (fp == NULL) {
        printf("om: open model failed %s\n", path);
        return -1;
    }
    (void)fseek(fp, 0L, SEEK_END);
    model->model_size = (size_t)ftell(fp);
    (void)fseek(fp, 0L, SEEK_SET);
    ret = svp_acl_rt_malloc_cached(&model->model_mem, model->model_size, SVP_ACL_MEM_MALLOC_NORMAL_ONLY);
    if (ret != SVP_ACL_SUCCESS) {
        fclose(fp);
        return -1;
    }
    if (fread(model->model_mem, model->model_size, 1, fp) != 1) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    (void)svp_acl_rt_mem_flush(model->model_mem, model->model_size);
    ret = svp_acl_mdl_load_from_mem(model->model_mem, model->model_size, &model->model_id);
    if (ret != SVP_ACL_SUCCESS) {
        printf("om: load model failed ret=%d\n", ret);
        return -1;
    }
    model->loaded = 1;
    model->desc = svp_acl_mdl_create_desc();
    if (model->desc == NULL || svp_acl_mdl_get_desc(model->desc, model->model_id) != SVP_ACL_SUCCESS) {
        return -1;
    }
    printf("om: loaded %s size=%zu model_id=%u\n", path, model->model_size, model->model_id);
    return app_create_buffers(model);
}

static void app_free_tensor_bufs(app_tensor_buf *bufs, size_t count)
{
    size_t i;
    if (bufs == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        if (bufs[i].buffer != NULL) {
            (void)svp_acl_destroy_data_buffer(bufs[i].buffer);
        }
        if (bufs[i].data != NULL) {
            (void)svp_acl_rt_free(bufs[i].data);
        }
    }
    free(bufs);
}

static void app_unload_model(app_model *model)
{
    app_free_tensor_bufs(model->input_bufs, model->input_count);
    app_free_tensor_bufs(model->output_bufs, model->output_count);
    if (model->input != NULL) {
        (void)svp_acl_mdl_destroy_dataset(model->input);
    }
    if (model->output != NULL) {
        (void)svp_acl_mdl_destroy_dataset(model->output);
    }
    if (model->desc != NULL) {
        (void)svp_acl_mdl_destroy_desc(model->desc);
    }
    if (model->loaded) {
        (void)svp_acl_mdl_unload(model->model_id);
    }
    if (model->model_mem != NULL) {
        (void)svp_acl_rt_free(model->model_mem);
    }
    memset(model, 0, sizeof(*model));
}

static unsigned char clip_u8(int value)
{
    if (value < 0) {
        return 0;
    }
    if (value > 255) {
        return 255;
    }
    return (unsigned char)value;
}

static void app_yuv420sp_to_input(const ot_video_frame *frame, float *input)
{
    const unsigned char *y_base = (const unsigned char *)(td_uintptr_t)frame->virt_addr[0];
    const unsigned char *uv_base = (const unsigned char *)(td_uintptr_t)frame->virt_addr[1];
    td_u32 x;
    td_u32 y;
    size_t plane = APP_DET_WIDTH * APP_DET_HEIGHT;

    for (y = 0; y < APP_DET_HEIGHT; y++) {
        const unsigned char *y_row = y_base + y * frame->stride[0];
        const unsigned char *uv_row = uv_base + (y / 2) * frame->stride[1];
        for (x = 0; x < APP_DET_WIDTH; x++) {
            int yy = y_row[x];
            int u = uv_row[(x / 2) * 2] - 128;
            int v = uv_row[(x / 2) * 2 + 1] - 128;
            int r = yy + (int)(1.402f * v);
            int g = yy - (int)(0.344136f * u + 0.714136f * v);
            int b = yy + (int)(1.772f * u);
            size_t idx = y * APP_DET_WIDTH + x;

            /* InsightFace SCRFD preprocessing uses blobFromImage(..., swapRB=True). */
            input[idx] = ((float)clip_u8(r) - 127.5f) / 128.0f;
            input[plane + idx] = ((float)clip_u8(g) - 127.5f) / 128.0f;
            input[plane * 2 + idx] = ((float)clip_u8(b) - 127.5f) / 128.0f;
        }
    }
}

static void app_yuv420sp_get_rgb(const ot_video_frame *frame, float fx, float fy, unsigned char *r,
    unsigned char *g, unsigned char *b)
{
    int x = (int)(fx + 0.5f);
    int y = (int)(fy + 0.5f);
    const unsigned char *y_row;
    const unsigned char *uv_row;
    int yy;
    int u;
    int v;

    if (x < 0) {
        x = 0;
    } else if (x >= (int)frame->width) {
        x = (int)frame->width - 1;
    }
    if (y < 0) {
        y = 0;
    } else if (y >= (int)frame->height) {
        y = (int)frame->height - 1;
    }

    y_row = (const unsigned char *)(td_uintptr_t)frame->virt_addr[0] + y * frame->stride[0];
    uv_row = (const unsigned char *)(td_uintptr_t)frame->virt_addr[1] + (y / 2) * frame->stride[1];
    yy = y_row[x];
    u = uv_row[(x / 2) * 2] - 128;
    v = uv_row[(x / 2) * 2 + 1] - 128;
    *r = clip_u8(yy + (int)(1.402f * v));
    *g = clip_u8(yy - (int)(0.344136f * u + 0.714136f * v));
    *b = clip_u8(yy + (int)(1.772f * u));
}

static int app_solve_4x4(float a[4][5], float x[4])
{
    int i;
    int j;
    int k;

    for (i = 0; i < 4; i++) {
        int pivot = i;
        float max_val = fabsf(a[i][i]);
        for (j = i + 1; j < 4; j++) {
            float v = fabsf(a[j][i]);
            if (v > max_val) {
                max_val = v;
                pivot = j;
            }
        }
        if (max_val < 1e-6f) {
            return -1;
        }
        if (pivot != i) {
            for (k = i; k < 5; k++) {
                float tmp = a[i][k];
                a[i][k] = a[pivot][k];
                a[pivot][k] = tmp;
            }
        }
        {
            float div = a[i][i];
            for (k = i; k < 5; k++) {
                a[i][k] /= div;
            }
        }
        for (j = 0; j < 4; j++) {
            float factor;
            if (j == i) {
                continue;
            }
            factor = a[j][i];
            for (k = i; k < 5; k++) {
                a[j][k] -= factor * a[i][k];
            }
        }
    }

    for (i = 0; i < 4; i++) {
        x[i] = a[i][4];
    }
    return 0;
}

static int app_estimate_dst_to_src(const float src[10], float affine[4])
{
    static const float dst[10] = {
        38.2946f, 51.6963f, 73.5318f, 51.5014f, 56.0252f, 71.7366f,
        41.5493f, 92.3655f, 70.7299f, 92.2041f
    };
    float normal[4][5] = {{0}};
    int i;
    int r;
    int c;

    for (i = 0; i < 5; i++) {
        float dx = dst[i * 2];
        float dy = dst[i * 2 + 1];
        float row_x[4] = {dx, -dy, 1.0f, 0.0f};
        float row_y[4] = {dy, dx, 0.0f, 1.0f};
        for (r = 0; r < 4; r++) {
            for (c = 0; c < 4; c++) {
                normal[r][c] += row_x[r] * row_x[c] + row_y[r] * row_y[c];
            }
            normal[r][4] += row_x[r] * src[i * 2] + row_y[r] * src[i * 2 + 1];
        }
    }

    return app_solve_4x4(normal, affine);
}

static void app_face_to_rec_input(const ot_video_frame *frame, const app_face_box *face, float *input)
{
    float affine[4];
    size_t plane = APP_REC_WIDTH * APP_REC_HEIGHT;
    int use_affine = (app_estimate_dst_to_src(face->kps, affine) == 0);
    int y;
    int x;

    for (y = 0; y < APP_REC_HEIGHT; y++) {
        for (x = 0; x < APP_REC_WIDTH; x++) {
            float sx;
            float sy;
            unsigned char r;
            unsigned char g;
            unsigned char b;
            size_t idx = y * APP_REC_WIDTH + x;

            if (use_affine) {
                sx = affine[0] * x - affine[1] * y + affine[2];
                sy = affine[1] * x + affine[0] * y + affine[3];
            } else {
                sx = face->x1 + (face->x2 - face->x1) * x / (float)(APP_REC_WIDTH - 1);
                sy = face->y1 + (face->y2 - face->y1) * y / (float)(APP_REC_HEIGHT - 1);
            }
            app_yuv420sp_get_rgb(frame, sx, sy, &r, &g, &b);
            input[idx] = ((float)r - 127.5f) / 127.5f;
            input[plane + idx] = ((float)g - 127.5f) / 127.5f;
            input[plane * 2 + idx] = ((float)b - 127.5f) / 127.5f;
        }
    }
}

static float app_normalize_feature(float *feature, size_t dim)
{
    size_t i;
    float norm = 0.0f;
    for (i = 0; i < dim; i++) {
        norm += feature[i] * feature[i];
    }
    norm = sqrtf(norm);
    if (norm < 1e-6f) {
        return 0.0f;
    }
    for (i = 0; i < dim; i++) {
        feature[i] /= norm;
    }
    return norm;
}

static int app_has_bin_suffix(const char *name)
{
    size_t len = strlen(name);
    return (len > 4 && strcmp(name + len - 4, ".bin") == 0);
}

static void app_feature_name_from_file(const char *file, char *name, size_t name_size)
{
    size_t len;
    if (name_size == 0) {
        return;
    }
    (void)snprintf(name, name_size, "%s", file);
    len = strlen(name);
    if (len > 4 && strcmp(name + len - 4, ".bin") == 0) {
        name[len - 4] = '\0';
    }
}

static int app_load_one_user_feature(const char *path, const char *name, app_user_feature *user)
{
    FILE *fp = fopen(path, "rb");
    struct stat st;
    if (fp == NULL) {
        printf("face: feature not found: %s\n", path);
        return -1;
    }
    if (fread(user->feature, sizeof(float), APP_REC_DIM, fp) != APP_REC_DIM) {
        fclose(fp);
        printf("face: read feature failed: %s\n", path);
        return -1;
    }
    fclose(fp);
    (void)app_normalize_feature(user->feature, APP_REC_DIM);
    (void)snprintf(user->name, sizeof(user->name), "%s", name);
    user->mtime = 0;
    if (stat(path, &st) == 0) {
        user->mtime = st.st_mtime;
    }
    printf("face: loaded registered feature: %s -> %s\n", path, user->name);
    return 0;
}

static int app_load_registered_features(void)
{
    DIR *dir;
    struct dirent *ent;
    size_t count = 0;

    dir = opendir(APP_FACE_FEATURE_DIR);
    if (dir == NULL) {
        printf("face: feature dir not found: %s\n", APP_FACE_FEATURE_DIR);
        return -1;
    }
    while ((ent = readdir(dir)) != NULL && count < APP_MAX_USERS) {
        char path[160];
        char name[APP_USER_NAME_LEN];
        if (!app_has_bin_suffix(ent->d_name)) {
            continue;
        }
        app_feature_name_from_file(ent->d_name, name, sizeof(name));
        snprintf(path, sizeof(path), "%s/%s", APP_FACE_FEATURE_DIR, ent->d_name);
        if (app_load_one_user_feature(path, name, &g_detector.users[count]) == 0) {
            count++;
        }
    }
    closedir(dir);
    g_detector.user_count = count;
    if (count == 0) {
        printf("face: no registered users in %s\n", APP_FACE_FEATURE_DIR);
        return -1;
    }
    printf("face: loaded %zu registered user(s)\n", count);
    return 0;
}

static float app_recognize_face(const ot_video_frame *frame, const app_face_box *face, const char **best_name)
{
    float feature[APP_REC_DIM];
    const float *output;
    size_t i;
    float best_sim = -1.0f;
    svp_acl_error ret;

    if (best_name != NULL) {
        *best_name = "unknown";
    }
    if (!g_detector.rec_ready) {
        return -1.0f;
    }
    app_face_to_rec_input(frame, face, (float *)g_detector.rec.input_bufs[0].data);
    (void)svp_acl_rt_mem_flush(g_detector.rec.input_bufs[0].data, g_detector.rec.input_bufs[0].size);
    ret = svp_acl_mdl_execute(g_detector.rec.model_id, g_detector.rec.input, g_detector.rec.output);
    if (ret != SVP_ACL_SUCCESS) {
        printf("rec: execute failed ret=%d\n", ret);
        return -1.0f;
    }
    (void)svp_acl_rt_mem_invalidate(g_detector.rec.output_bufs[0].data, g_detector.rec.output_bufs[0].size);
    output = (const float *)g_detector.rec.output_bufs[0].data;
    for (i = 0; i < APP_REC_DIM; i++) {
        feature[i] = output[i];
    }
    if (app_normalize_feature(feature, APP_REC_DIM) <= 0.0f) {
        return -1.0f;
    }
    for (size_t u = 0; u < g_detector.user_count; u++) {
        float sim = 0.0f;
        for (i = 0; i < APP_REC_DIM; i++) {
            sim += feature[i] * g_detector.users[u].feature[i];
        }
        if (sim > best_sim) {
            best_sim = sim;
            if (best_name != NULL) {
                *best_name = g_detector.users[u].name;
            }
        }
    }
    return best_sim;
}

static float app_iou(const app_face_box *a, const app_face_box *b)
{
    float xx1 = fmaxf(a->x1, b->x1);
    float yy1 = fmaxf(a->y1, b->y1);
    float xx2 = fminf(a->x2, b->x2);
    float yy2 = fminf(a->y2, b->y2);
    float w = fmaxf(0.0f, xx2 - xx1);
    float h = fmaxf(0.0f, yy2 - yy1);
    float inter = w * h;
    float area_a = fmaxf(0.0f, a->x2 - a->x1) * fmaxf(0.0f, a->y2 - a->y1);
    float area_b = fmaxf(0.0f, b->x2 - b->x1) * fmaxf(0.0f, b->y2 - b->y1);
    return inter / (area_a + area_b - inter + 1e-6f);
}

static void app_add_candidate(app_face_box *boxes, td_u32 *count, const app_face_box *box)
{
    td_u32 i;
    td_u32 worst = 0;

    if (*count < APP_MAX_CANDIDATES) {
        boxes[*count] = *box;
        (*count)++;
        return;
    }
    for (i = 1; i < APP_MAX_CANDIDATES; i++) {
        if (boxes[i].score < boxes[worst].score) {
            worst = i;
        }
    }
    if (box->score > boxes[worst].score) {
        boxes[worst] = *box;
    }
}

static void app_decode_branch(app_model *model, int out_base, int stride, app_face_box *boxes, td_u32 *count)
{
    const float *scores = (const float *)model->output_bufs[out_base].data;
    const float *bbox = (const float *)model->output_bufs[out_base + 1].data;
    const float *kps = (const float *)model->output_bufs[out_base + 2].data;
    int kps_row_stride = (int)(model->output_bufs[out_base + 2].stride / sizeof(float));
    int feat_w = APP_DET_WIDTH / stride;
    int feat_h = APP_DET_HEIGHT / stride;
    int anchors = 2;
    int y;
    int x;
    int a;

    for (y = 0; y < feat_h; y++) {
        for (x = 0; x < feat_w; x++) {
            for (a = 0; a < anchors; a++) {
                int idx = (y * feat_w + x) * anchors + a;
                float score = scores[idx * 4]; /* OM output is stride-aligned: one FP32 value every 16 bytes. */
                if (score < APP_DET_THRESHOLD) {
                    continue;
                }
                {
                    const float *d = bbox + idx * 4;
                    float cx = (float)x * stride;
                    float cy = (float)y * stride;
                    app_face_box box;
                    box.x1 = fmaxf(0.0f, cx - d[0] * stride);
                    box.y1 = fmaxf(0.0f, cy - d[1] * stride);
                    box.x2 = fminf((float)(APP_DET_WIDTH - 1), cx + d[2] * stride);
                    box.y2 = fminf((float)(APP_DET_HEIGHT - 1), cy + d[3] * stride);
                    box.score = score;
                    for (int p = 0; p < 5; p++) {
                        const float *kp = kps + idx * kps_row_stride;
                        box.kps[p * 2] = fminf((float)(APP_DET_WIDTH - 1),
                            fmaxf(0.0f, cx + kp[p * 2] * stride));
                        box.kps[p * 2 + 1] = fminf((float)(APP_DET_HEIGHT - 1),
                            fmaxf(0.0f, cy + kp[p * 2 + 1] * stride));
                    }
                    if (box.x2 > box.x1 && box.y2 > box.y1) {
                        app_add_candidate(boxes, count, &box);
                    }
                }
            }
        }
    }
}

static td_u32 app_postprocess(app_model *model, app_face_box *final_boxes)
{
    app_face_box candidates[APP_MAX_CANDIDATES];
    td_u32 cand_count = 0;
    td_u32 final_count = 0;
    td_u32 i;

    /* OM output order observed on board: stride 32, stride 16, stride 8. */
    app_decode_branch(model, 0, 32, candidates, &cand_count);
    app_decode_branch(model, 3, 16, candidates, &cand_count);
    app_decode_branch(model, 6, 8, candidates, &cand_count);

    while (cand_count > 0 && final_count < APP_MAX_FACES) {
        td_u32 best = 0;
        td_u32 write = 0;
        for (i = 1; i < cand_count; i++) {
            if (candidates[i].score > candidates[best].score) {
                best = i;
            }
        }
        final_boxes[final_count++] = candidates[best];
        for (i = 0; i < cand_count; i++) {
            if (i == best) {
                continue;
            }
            if (app_iou(&candidates[i], &candidates[best]) <= APP_NMS_THRESHOLD) {
                candidates[write++] = candidates[i];
            }
        }
        cand_count = write;
    }
    return final_count;
}

static void app_scale_rect(const app_face_box *src, const ot_video_frame_info *detect_frame,
    const ot_video_frame_info *show_frame, ot_sample_svp_rect *dst)
{
    int left = (int)(src->x1 * show_frame->video_frame.width / detect_frame->video_frame.width);
    int top = (int)(src->y1 * show_frame->video_frame.height / detect_frame->video_frame.height);
    int right = (int)(src->x2 * show_frame->video_frame.width / detect_frame->video_frame.width);
    int bottom = (int)(src->y2 * show_frame->video_frame.height / detect_frame->video_frame.height);
    left &= ~1;
    top &= ~1;
    right &= ~1;
    bottom &= ~1;
    dst->point[0].x = left;
    dst->point[0].y = top;
    dst->point[1].x = right;
    dst->point[1].y = top;
    dst->point[2].x = right;
    dst->point[2].y = bottom;
    dst->point[3].x = left;
    dst->point[3].y = bottom;
}

td_s32 app_detect_start(const td_char *unused_model_path)
{
    svp_acl_error ret;

    (void)unused_model_path;
    if (g_detector.started) {
        return TD_SUCCESS;
    }
    ret = svp_acl_init(TD_NULL);
    if (ret != SVP_ACL_SUCCESS) {
        printf("om: svp_acl_init failed ret=%d\n", ret);
        return TD_FAILURE;
    }
    ret = svp_acl_rt_set_device(APP_DEVICE_ID);
    if (ret != SVP_ACL_SUCCESS) {
        printf("om: set device failed ret=%d\n", ret);
        (void)svp_acl_finalize();
        return TD_FAILURE;
    }
    ret = svp_acl_rt_create_context(&g_detector.context, APP_DEVICE_ID);
    if (ret != SVP_ACL_SUCCESS) {
        printf("om: create context failed ret=%d\n", ret);
        (void)svp_acl_rt_reset_device(APP_DEVICE_ID);
        (void)svp_acl_finalize();
        return TD_FAILURE;
    }
    if (app_load_model(APP_DET_MODEL_PATH, &g_detector.det) != 0) {
        if (g_detector.context != TD_NULL) {
            (void)svp_acl_rt_destroy_context(g_detector.context);
        }
        (void)svp_acl_rt_reset_device(APP_DEVICE_ID);
        (void)svp_acl_finalize();
        return TD_FAILURE;
    }
    if (app_load_model(APP_REC_MODEL_PATH, &g_detector.rec) == 0 &&
        app_load_registered_features() == 0) {
        g_detector.rec_ready = 1;
        printf("face recognizer ready: model=%s users=%zu threshold=%.2f\n",
            APP_REC_MODEL_PATH, g_detector.user_count, APP_REC_THRESHOLD);
    } else {
        printf("face recognizer disabled; detector will still run.\n");
        app_unload_model(&g_detector.rec);
    }
    g_detector.started = 1;
    printf("om detector started: %s input=%dx%d\n", APP_DET_MODEL_PATH, APP_DET_WIDTH, APP_DET_HEIGHT);
    return TD_SUCCESS;
}

void app_detect_stop(void)
{
    if (!g_detector.started) {
        return;
    }
    app_unload_model(&g_detector.rec);
    app_unload_model(&g_detector.det);
    if (g_detector.context != TD_NULL) {
        (void)svp_acl_rt_destroy_context(g_detector.context);
    }
    (void)svp_acl_rt_reset_device(APP_DEVICE_ID);
    (void)svp_acl_finalize();
    memset(&g_detector, 0, sizeof(g_detector));
}

td_bool app_detect_is_started(void)
{
    return g_detector.started ? TD_TRUE : TD_FALSE;
}

td_s32 app_detect_get_input_size(ot_size *size)
{
    if (size == TD_NULL || !g_detector.started) {
        return TD_FAILURE;
    }
    size->width = APP_DET_WIDTH;
    size->height = APP_DET_HEIGHT;
    return TD_SUCCESS;
}

td_s32 app_detect_process_frame(const ot_video_frame_info *detect_frame,
    const ot_video_frame_info *show_frame, ot_sample_svp_rect_info *rect)
{
    ot_video_frame mapped_frame;
    app_face_box faces[APP_MAX_FACES];
    td_u32 face_count;
    td_u32 i;
    td_u32 size_y;
    td_u32 size_uv;
    svp_acl_error ret;

    if (!g_detector.started || detect_frame == TD_NULL || show_frame == TD_NULL || rect == TD_NULL) {
        return TD_FAILURE;
    }
    ret = svp_acl_rt_set_current_context(g_detector.context);
    if (ret != SVP_ACL_SUCCESS) {
        printf("om: set current context failed ret=%d\n", ret);
        return TD_FAILURE;
    }
    if (detect_frame->video_frame.width != APP_DET_WIDTH || detect_frame->video_frame.height != APP_DET_HEIGHT) {
        printf("om: unexpected detect frame %ux%u\n", detect_frame->video_frame.width, detect_frame->video_frame.height);
        return TD_FAILURE;
    }

    mapped_frame = detect_frame->video_frame;
    size_y = mapped_frame.stride[0] * mapped_frame.height;
    size_uv = mapped_frame.stride[1] * mapped_frame.height / 2;
    mapped_frame.virt_addr[0] = ss_mpi_sys_mmap(mapped_frame.phys_addr[0], size_y);
    mapped_frame.virt_addr[1] = ss_mpi_sys_mmap(mapped_frame.phys_addr[1], size_uv);
    if (mapped_frame.virt_addr[0] == TD_NULL || mapped_frame.virt_addr[1] == TD_NULL) {
        printf("om: mmap frame failed\n");
        if (mapped_frame.virt_addr[0] != TD_NULL) {
            (void)ss_mpi_sys_munmap(mapped_frame.virt_addr[0], size_y);
        }
        return TD_FAILURE;
    }

    app_yuv420sp_to_input(&mapped_frame, (float *)g_detector.det.input_bufs[0].data);
    (void)svp_acl_rt_mem_flush(g_detector.det.input_bufs[0].data, g_detector.det.input_bufs[0].size);
    ret = svp_acl_mdl_execute(g_detector.det.model_id, g_detector.det.input, g_detector.det.output);
    if (ret != SVP_ACL_SUCCESS) {
        printf("om: execute failed ret=%d\n", ret);
        (void)ss_mpi_sys_munmap(mapped_frame.virt_addr[0], size_y);
        (void)ss_mpi_sys_munmap(mapped_frame.virt_addr[1], size_uv);
        return TD_FAILURE;
    }
    for (i = 0; i < g_detector.det.output_count; i++) {
        (void)svp_acl_rt_mem_invalidate(g_detector.det.output_bufs[i].data, g_detector.det.output_bufs[i].size);
    }

    (void)memset_s(rect, sizeof(*rect), 0, sizeof(*rect));
    face_count = app_postprocess(&g_detector.det, faces);
    for (i = 0; i < face_count && rect->num < OT_SVP_RECT_NUM; i++) {
        const char *best_name = "unknown";
        float sim = app_recognize_face(&mapped_frame, &faces[i], &best_name);
        int matched = (sim >= APP_REC_THRESHOLD);
        app_scale_rect(&faces[i], detect_frame, show_frame, &rect->rect[rect->num]);
        rect->ids[rect->num] = matched ? 1 : 0;
        rect->num++;
        printf("face-id: %s similarity=%.3f threshold=%.2f\n",
            matched ? best_name : "unknown", sim, APP_REC_THRESHOLD);
    }
    if (face_count > 0) {
        printf("om-face: count=%u best=(%.0f,%.0f,%.0f,%.0f) score=%.3f\n", face_count,
            faces[0].x1, faces[0].y1, faces[0].x2 - faces[0].x1, faces[0].y2 - faces[0].y1, faces[0].score);
    } else {
        printf("om-face: count=0\n");
    }

    (void)ss_mpi_sys_munmap(mapped_frame.virt_addr[0], size_y);
    (void)ss_mpi_sys_munmap(mapped_frame.virt_addr[1], size_uv);
    return TD_SUCCESS;
}

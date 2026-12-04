// OpenXR scene child process: reading gaze every frame keeps eye cameras at display rate.
#define XR_USE_GRAPHICS_API_VULKAN
#include "scene.h"

#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "common.h"
#include "gaze_test.h"
#include "geometry.h"
#include "link.h"
#include "playground.h"
#include "targets.h"
#include "test_result.h"
#include "tracker_record.h"
#include "vk_util.h"

[[noreturn]] static void die(const std::string &msg) {
    fprintf(stderr, "scene: %s\n", msg.c_str());
    g_link.send("error " + msg);
    exit(1);
}
#define XR(call)                                                                                                       \
    do {                                                                                                               \
        const XrResult r_ = (call);                                                                                    \
        if (XR_FAILED(r_)) die(std::string(#call) + " failed: " + std::to_string(r_));                                 \
    } while (0)
#define VK(call)                                                                                                       \
    do {                                                                                                               \
        const VkResult r_ = (call);                                                                                    \
        if (r_ != VK_SUCCESS) die(std::string(#call) + " failed: " + std::to_string(r_));                              \
    } while (0)

static Quat quat(XrQuaternionf q) { return {q.x, q.y, q.z, q.w}; }
static V3 vec(XrVector3f v) { return {v.x, v.y, v.z}; }

namespace {

struct Rgb {
    float r, g, b;
};
constexpr double kHalfIpd = 0.032; // m
Rgb accent(bool bright) { return bright ? Rgb{0.7F, 0.3F, 0.0F} : Rgb{0.9F, 0.8F, 0.1F}; }
Rgb idle(bool bright) { return bright ? Rgb{0.55F, 0.55F, 0.65F} : Rgb{0.3F, 0.3F, 0.4F}; }
struct Rects;
struct Proj;

class Scene {
  public:
    int run();

  private:
    void create_instance();
    void create_vulkan();
    void create_session();
    void create_swapchains();
    bool handle_commands();
    void poll_events();
    void on_state(XrSessionState st);
    void frame();
    void step_test(double ts); // ts: CLOCK_MONOTONIC now; test timing uses t_disp
    void cal_step(QuickRun::Step ev, double ts);
    void read_gaze(XrTime t, double ts);
    void end_frame(const XrFrameState &fs);
    void draw_eye(int e, const XrView &view);
    void draw_dot(int e, const XrView &view);
    void play_command(const std::string &c);
    void play_gaze(bool valid, V3 g, int64_t st, double ts);
    void draw_play(int e, const XrView &view, double ts);
    void draw_trail(const Proj &pj, Rects &rs, bool bright, double ts);
    void draw_eyes(const Proj &pj, Rects &rs) const;
    void draw_tiles(const Proj &pj, Rects &rs, bool bright) const;
    void draw_depth(const Proj &pj, Rects &rs, bool bright, double ts) const;
    static void draw_dot_ahead(const Proj &pj, Rects &rs, bool bright);
    void draw_cursor(const Proj &pj, Rects &rs, bool bright) const;
    // TEST and CCAL run the dots (QuickRun); PLAY is the playground.
    enum class Mode { IDLE, TEST, CCAL, PLAY };
    [[nodiscard]] bool dots_on() const { return mode == Mode::TEST || mode == Mode::CCAL; }
    [[nodiscard]] bool showing() const { return dots_on() && focused && quick.on_dot(); }
    template <class F> F xr_fn(const char *name) const {
        PFN_xrVoidFunction f = nullptr;
        XR(xrGetInstanceProcAddr(xr, name, &f));
        return reinterpret_cast<F>(f);
    }

    static constexpr float kRoomGrey = 0.18F;

    XrInstance xr = XR_NULL_HANDLE;
    XrSystemId sys = XR_NULL_SYSTEM_ID;
    VkInstance vk = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t qfam = 0;
    XrSession session = XR_NULL_HANDLE;
    XrSpace view_space = XR_NULL_HANDLE, gaze_space = XR_NULL_HANDLE;
    XrActionSet aset = XR_NULL_HANDLE;
    // Drawing uses vkCmdClearAttachments only (no shaders/pipelines).
    VkRenderPass rp = VK_NULL_HANDLE;
    struct Eye {
        XrSwapchain sc = XR_NULL_HANDLE;
        int w = 0, h = 0;
        std::vector<VkImageView> views;
        std::vector<VkFramebuffer> fb;
    } eye[2];
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;

    std::vector<Sample> samples;
    QuickRun quick;
    bool running = false, focused = false, quit = false, exit_req = false;
    Mode mode = Mode::IDLE;
    int cal_dot = -1; // active recording dot index (-1 = none)
    double cal_rec = 0;
    double nofocus = 0;
    double t_disp = 0; // predictedDisplayTime, s
    double t_frame = 0; // CLOCK_MONOTONIC at this frame's start, s
    int reported_hz = 0;

    PlayOptions opt;
    GazeHistory hist;
    std::vector<VkClearRect> rect_buf[5]; // reused across frames: [0] general, [1..4] trail age buckets
    V3 gaze_now{0, 0, -1};
    bool gaze_ok = false;
    TrackerRecord trec;
    EyeRecord er;
    double er_seen = -10;
    bool rec_on = false;
    double rec_retry = 0;
    [[nodiscard]] bool er_fresh(double ts) const { return ts - er_seen < 0.5; }
    [[nodiscard]] float play_bg() const {
        const float lv[3] = {kDark, kMedium, kBright};
        return lv[opt.bg];
    }
};

int Scene::run() {
    create_instance();
    create_vulkan();
    create_session();
    create_swapchains();
    while (!quit) {
        if (!handle_commands()) {
            if (running && !exit_req) {
                XR(xrRequestExitSession(session));
                exit_req = true;
            }
            if (!running) quit = true;
        }
        poll_events();
        if (running) frame();
        else std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    // Children before parents, so Vulkan validation layers stay quiet at exit.
    vkDeviceWaitIdle(dev);
    vkDestroyFence(dev, fence, nullptr);
    vkDestroyCommandPool(dev, pool, nullptr); // frees cmd
    for (const auto &e : eye) {
        for (VkFramebuffer fb : e.fb) vkDestroyFramebuffer(dev, fb, nullptr);
        for (VkImageView v : e.views) vkDestroyImageView(dev, v, nullptr);
        xrDestroySwapchain(e.sc);
    }
    vkDestroyRenderPass(dev, rp, nullptr);
    xrDestroySession(session);
    vkDestroyDevice(dev, nullptr);
    xrDestroyInstance(xr);
    vkDestroyInstance(vk, nullptr);
    return 0;
}

void Scene::create_instance() {
    uint32_t n = 0;
    XR(xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr));
    std::vector<XrExtensionProperties> ep(n, {XR_TYPE_EXTENSION_PROPERTIES});
    XR(xrEnumerateInstanceExtensionProperties(nullptr, n, &n, ep.data()));
    auto has = [&](const char *e) {
        return std::any_of(ep.begin(), ep.end(),
                           [&](const XrExtensionProperties &p) { return !strcmp(p.extensionName, e); });
    };
    if (!has(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME)) die("the OpenXR runtime has no eye gaze extension");
    std::vector<const char *> exts = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME};
    XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
    snprintf(ici.applicationInfo.applicationName, sizeof ici.applicationInfo.applicationName, "%s", kSceneApp);
    ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0); // the Frame's runtime refuses 1.1
    ici.enabledExtensionCount = static_cast<uint32_t>(exts.size());
    ici.enabledExtensionNames = exts.data();
    XR(xrCreateInstance(&ici, &xr));
    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XR(xrGetSystem(xr, &sgi, &sys));
    XrSystemEyeGazeInteractionPropertiesEXT egp{XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, &egp};
    XR(xrGetSystemProperties(xr, sys, &sp));
    if (!egp.supportsEyeGazeInteraction) die(kNoEyes);
}

void Scene::create_vulkan() {
    auto get_req = xr_fn<PFN_xrGetVulkanGraphicsRequirements2KHR>("xrGetVulkanGraphicsRequirements2KHR");
    auto create_vk_instance = xr_fn<PFN_xrCreateVulkanInstanceKHR>("xrCreateVulkanInstanceKHR");
    auto get_vk_device = xr_fn<PFN_xrGetVulkanGraphicsDevice2KHR>("xrGetVulkanGraphicsDevice2KHR");
    auto create_vk_device = xr_fn<PFN_xrCreateVulkanDeviceKHR>("xrCreateVulkanDeviceKHR");
    XrGraphicsRequirementsVulkan2KHR greq{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    XR(get_req(xr, sys, &greq));
    VkApplicationInfo vai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    vai.pApplicationName = "frame-eyecal";
    vai.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo vici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    vici.pApplicationInfo = &vai;
    XrVulkanInstanceCreateInfoKHR xvici{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    xvici.systemId = sys;
    xvici.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xvici.vulkanCreateInfo = &vici;
    VkResult vkr = VK_SUCCESS;
    XR(create_vk_instance(xr, &xvici, &vk, &vkr));
    VK(vkr);
    XrVulkanGraphicsDeviceGetInfoKHR gdi{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    gdi.systemId = sys;
    gdi.vulkanInstance = vk;
    XR(get_vk_device(xr, &gdi, &phys));
    qfam = graphics_qfam(phys);
    if (qfam == UINT32_MAX) die("no graphics queue");
    const float prio = 1;
    VkDeviceQueueCreateInfo dqci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    dqci.queueFamilyIndex = qfam;
    dqci.queueCount = 1;
    dqci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &dqci;
    XrVulkanDeviceCreateInfoKHR xdci{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    xdci.systemId = sys;
    xdci.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xdci.vulkanPhysicalDevice = phys;
    xdci.vulkanCreateInfo = &dci;
    XR(create_vk_device(xr, &xdci, &dev, &vkr));
    VK(vkr);
    vkGetDeviceQueue(dev, qfam, 0, &queue);
}

void Scene::create_session() {
    XrGraphicsBindingVulkan2KHR gb{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
    gb.instance = vk;
    gb.physicalDevice = phys;
    gb.device = dev;
    gb.queueFamilyIndex = qfam;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO, &gb, 0, sys};
    XR(xrCreateSession(xr, &sci, &session));
    XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    rsci.poseInReferenceSpace.orientation.w = 1;
    XR(xrCreateReferenceSpace(session, &rsci, &view_space));

    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    snprintf(asci.actionSetName, sizeof asci.actionSetName, "eyecal");
    snprintf(asci.localizedActionSetName, sizeof asci.localizedActionSetName, "Frame-EyeCal");
    XR(xrCreateActionSet(xr, &asci, &aset));
    XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
    aci.actionType = XR_ACTION_TYPE_POSE_INPUT;
    snprintf(aci.actionName, sizeof aci.actionName, "gaze");
    snprintf(aci.localizedActionName, sizeof aci.localizedActionName, "Gaze");
    XrAction gaze = XR_NULL_HANDLE;
    XR(xrCreateAction(aset, &aci, &gaze));
    XrPath profile = XR_NULL_PATH, gaze_path = XR_NULL_PATH;
    XR(xrStringToPath(xr, "/interaction_profiles/ext/eye_gaze_interaction", &profile));
    XR(xrStringToPath(xr, "/user/eyes_ext/input/gaze_ext/pose", &gaze_path));
    XrActionSuggestedBinding sb{gaze, gaze_path};
    XrInteractionProfileSuggestedBinding ispb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    ispb.interactionProfile = profile;
    ispb.countSuggestedBindings = 1;
    ispb.suggestedBindings = &sb;
    XR(xrSuggestInteractionProfileBindings(xr, &ispb));
    XrSessionActionSetsAttachInfo sasai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    sasai.countActionSets = 1;
    sasai.actionSets = &aset;
    XR(xrAttachSessionActionSets(session, &sasai));
    XrActionSpaceCreateInfo ascri{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    ascri.action = gaze;
    ascri.poseInActionSpace.orientation.w = 1;
    XR(xrCreateActionSpace(session, &ascri, &gaze_space));
}

void Scene::create_swapchains() {
    uint32_t n = 0;
    XrViewConfigurationView vcv[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    XR(xrEnumerateViewConfigurationViews(xr, sys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, vcv));
    XR(xrEnumerateSwapchainFormats(session, 0, &n, nullptr));
    std::vector<int64_t> fmts(n);
    XR(xrEnumerateSwapchainFormats(session, n, &n, fmts.data()));
    auto srgb = std::find_if(fmts.begin(), fmts.end(),
                             [](int64_t f) { return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB; });
    const int64_t format = srgb != fmts.end() ? *srgb : fmts[0];
    VkAttachmentDescription ad{};
    ad.format = static_cast<VkFormat>(format);
    ad.samples = VK_SAMPLE_COUNT_1_BIT;
    ad.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ad.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ad.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    ad.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    ad.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference ar{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sd{};
    sd.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sd.colorAttachmentCount = 1;
    sd.pColorAttachments = &ar;
    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = 1;
    rpci.pAttachments = &ad;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sd;
    VK(vkCreateRenderPass(dev, &rpci, nullptr, &rp));
    for (int e = 0; e < 2; e++) {
        XrSwapchainCreateInfo scci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        scci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
        scci.format = format;
        scci.sampleCount = scci.faceCount = scci.arraySize = scci.mipCount = 1;
        scci.width = vcv[e].recommendedImageRectWidth;
        scci.height = vcv[e].recommendedImageRectHeight;
        XR(xrCreateSwapchain(session, &scci, &eye[e].sc));
        eye[e].w = static_cast<int>(scci.width);
        eye[e].h = static_cast<int>(scci.height);
        XR(xrEnumerateSwapchainImages(eye[e].sc, 0, &n, nullptr));
        std::vector<XrSwapchainImageVulkan2KHR> imgs(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
        XR(xrEnumerateSwapchainImages(eye[e].sc, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader *>(imgs.data())));
        for (const auto &img : imgs) {
            VkImageViewCreateInfo ivci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            ivci.image = img.image;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = static_cast<VkFormat>(format);
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView view = VK_NULL_HANDLE;
            VK(vkCreateImageView(dev, &ivci, nullptr, &view));
            eye[e].views.push_back(view);
            VkFramebufferCreateInfo fbci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fbci.renderPass = rp;
            fbci.attachmentCount = 1;
            fbci.pAttachments = &view;
            fbci.width = scci.width;
            fbci.height = scci.height;
            fbci.layers = 1;
            VkFramebuffer fb = VK_NULL_HANDLE;
            VK(vkCreateFramebuffer(dev, &fbci, nullptr, &fb));
            eye[e].fb.push_back(fb);
        }
    }
    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = qfam;
    VK(vkCreateCommandPool(dev, &cpci, nullptr, &pool));
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = pool;
    cbai.commandBufferCount = 1;
    VK(vkAllocateCommandBuffers(dev, &cbai, &cmd));
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK(vkCreateFence(dev, &fci, nullptr, &fence));
}

bool Scene::handle_commands() {
    std::vector<std::string> cmds;
    bool alive = g_link.poll(cmds);
    for (const auto &c : cmds) {
        if (c == "test" || c == "ccal") {
            mode = c == "ccal" ? Mode::CCAL : Mode::TEST;
            cal_dot = -1;
            if (mode == Mode::CCAL) quick.start(-1, custom_cal_dots(), kCalTiming);
            else quick.start(-1);
            nofocus = now_s();
            samples.clear();
        }
        if (c == "cstop" && dots_on()) mode = Mode::IDLE;
        if (c == "quit") alive = false;
        if (c.rfind("play ", 0) == 0 || c == "pstop") play_command(c);
    }
    return alive;
}

void Scene::poll_events() {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(xr, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
            on_state(reinterpret_cast<XrEventDataSessionStateChanged *>(&ev)->state);
        ev.type = XR_TYPE_EVENT_DATA_BUFFER;
    }
}

void Scene::on_state(XrSessionState st) {
    if (st == XR_SESSION_STATE_READY) {
        XrSessionBeginInfo sbi{XR_TYPE_SESSION_BEGIN_INFO};
        sbi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        XR(xrBeginSession(session, &sbi));
        running = true;
    } else if (st == XR_SESSION_STATE_STOPPING) {
        XR(xrEndSession(session));
        running = false;
        quit = true;
    } else if (st == XR_SESSION_STATE_EXITING || st == XR_SESSION_STATE_LOSS_PENDING) {
        running = false;
        quit = true;
    }
    const bool was = focused;
    focused = st == XR_SESSION_STATE_FOCUSED;
    if (was && !focused && dots_on() && quick.on_dot()) { // discard partial dot on focus loss
        while (!samples.empty() && samples.back().dot == quick.dot()) samples.pop_back();
        quick.restart_dot();
        if (cal_dot == quick.dot()) cal_dot = -1;
    }
}

void Scene::frame() {
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    XR(xrWaitFrame(session, nullptr, &fs));
    XR(xrBeginFrame(session, nullptr));
    const double ts = t_frame = now_s();
    const int hz_now = fs.predictedDisplayPeriod > 0
                           ? static_cast<int>(lround(1e9 / static_cast<double>(fs.predictedDisplayPeriod)))
                           : 0;
    if (hz_now != reported_hz) {
        reported_hz = hz_now;
        g_link.send("hz " + std::to_string(hz_now));
    }
    t_disp = static_cast<double>(fs.predictedDisplayTime) * 1e-9;
    step_test(ts);
    read_gaze(fs.predictedDisplayTime, ts);
    end_frame(fs);
}

void Scene::step_test(double ts) {
    if (dots_on() && !focused && ts - nofocus > 10) {
        g_link.send(mode == Mode::CCAL ? "cnofocus" : "nofocus");
        mode = Mode::IDLE;
    }
    if (!dots_on() || !focused) return;
    nofocus = ts;
    const QuickRun::Step ev = quick.step(t_disp);
    if (mode == Mode::CCAL) cal_step(ev, ts);
    if (quick.done()) {
        const Mode was = mode;
        mode = Mode::IDLE;
        if (was == Mode::CCAL) {
            g_link.send("cdone");
            return;
        }
        TestResult r;
        g_link.send(evaluate(samples, r) ? "result " + measures_str(r) : std::string("result none"));
    }
}

// Emits "cdot ..." with CLOCK_MONOTONIC window matching the shim's capture clock.
void Scene::cal_step(QuickRun::Step ev, double ts) {
    if (ev.left >= 0 && cal_dot == ev.left) {
        const Dot &d = quick.dots()[ev.left];
        if (d.kind == DotKind::FIX)
            g_link.send(fmt("cdot %d %.3f %.3f %.3f %.6f %.6f", ev.left, d.yaw, d.pitch, d.dist, cal_rec, ts));
        cal_dot = -1;
    }
    if (ev.rec_started) {
        cal_dot = quick.dot();
        cal_rec = ts;
    }
}

void Scene::read_gaze(XrTime t, double ts) {
    XrActiveActionSet aas{aset, XR_NULL_PATH};
    XrActionsSyncInfo asi{XR_TYPE_ACTIONS_SYNC_INFO};
    asi.countActiveActionSets = 1;
    asi.activeActionSets = &aas;
    xrSyncActions(session, &asi); // XR_SESSION_NOT_FOCUSED is expected while overlay has focus
    XrEyeGazeSampleTimeEXT gst{XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT};
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION, &gst};
    xrLocateSpace(gaze_space, view_space, t, &loc);
    const bool orient_ok = (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0;
    const bool pos_ok = (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
    const V3 dir = orient_ok ? qrot(quat(loc.pose.orientation), {0, 0, -1}) : V3{0, 0, -1};
    if (mode == Mode::PLAY) { // intersect gaze ray with kPlayDist sphere from head origin
        const V3 g = orient_ok ? normalized((pos_ok ? vec(loc.pose.position) : V3{0, 0, 0}) + dir * kPlayDist) : dir;
        play_gaze(orient_ok, g, gst.time, ts);
    }
    if (!showing()) return;
    if (mode == Mode::CCAL) { // gaze only drives fixation-rest state; calibration frames come from shim
        quick.gaze(t_disp, orient_ok, dir, gst.time);
        return;
    }
    // Keep all frames from onset (phase 0 = settling); scoring filters recorded ones.
    Sample s{quick.dot(), quick.phase(), quick.forced(), gst.time, orient_ok && pos_ok, 0, 0};
    if (s.valid) {
        const Dot d = quick.now(t_disp);
        gaze_error(dir, vec(loc.pose.position), {d.yaw, d.pitch}, d.dist, s.eh, s.ev);
        s.ang = quick.pursuit_angle(t_disp);
    }
    samples.push_back(s);
    quick.gaze(t_disp, s.valid, s.valid ? dir : V3{0, 0, -1}, gst.time);
}

void Scene::end_frame(const XrFrameState &fs) {
    XrCompositionLayerProjectionView pv[2];
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    const XrCompositionLayerBaseHeader *layers[1] = {reinterpret_cast<const XrCompositionLayerBaseHeader *>(&layer)};
    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
    fei.displayTime = fs.predictedDisplayTime;
    fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    if (fs.shouldRender) {
        XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
        vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        vli.displayTime = fs.predictedDisplayTime;
        vli.space = view_space;
        XrViewState vs{XR_TYPE_VIEW_STATE};
        uint32_t n = 0;
        XR(xrLocateViews(session, &vli, &vs, 2, &n, views));
        for (int e = 0; e < 2; e++) {
            draw_eye(e, views[e]);
            pv[e] = XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            pv[e].pose = views[e].pose;
            pv[e].fov = views[e].fov;
            pv[e].subImage.swapchain = eye[e].sc;
            pv[e].subImage.imageRect.extent = {eye[e].w, eye[e].h};
        }
        layer.space = view_space;
        layer.viewCount = 2;
        layer.views = pv;
        fei.layerCount = 1;
        fei.layers = layers;
    }
    XR(xrEndFrame(session, &fei));
}

void Scene::draw_eye(int e, const XrView &view) {
    uint32_t idx = 0;
    XrSwapchainImageAcquireInfo sai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XR(xrAcquireSwapchainImage(eye[e].sc, &sai, &idx));
    XrSwapchainImageWaitInfo swi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    XR(xrWaitSwapchainImage(eye[e].sc, &swi));
    VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK(vkResetCommandBuffer(cmd, 0));
    VK(vkBeginCommandBuffer(cmd, &cbbi));
    float lvl = dots_on() && focused ? quick.bg() : kRoomGrey;
    if (mode == Mode::PLAY) lvl = play_bg();
    VkClearValue bg{};
    bg.color = {{lvl, lvl, lvl, 1}};
    VkRenderPassBeginInfo rpbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rpbi.renderPass = rp;
    rpbi.framebuffer = eye[e].fb[idx];
    rpbi.renderArea.extent = {static_cast<uint32_t>(eye[e].w), static_cast<uint32_t>(eye[e].h)};
    rpbi.clearValueCount = 1;
    rpbi.pClearValues = &bg;
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    if (dots_on() && focused && !quick.done()) draw_dot(e, view);
    if (mode == Mode::PLAY) draw_play(e, view, t_frame);
    vkCmdEndRenderPass(cmd);
    VK(vkEndCommandBuffer(cmd));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VK(vkQueueSubmit(queue, 1, &si, fence));
    VK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
    VK(vkResetFences(dev, 1, &fence));
    XrSwapchainImageReleaseInfo sri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    XR(xrReleaseSwapchainImage(eye[e].sc, &sri));
}

struct Rects {
    VkCommandBuffer cmd;
    int w, h;
    std::vector<VkClearRect> *v;
    [[nodiscard]] Rects with(std::vector<VkClearRect> &b) const { return {cmd, w, h, &b}; }
    void add(double cx, double cy, double half) const { box(cx - half, cy - half, cx + half, cy + half); }
    void frame(double x, double y, double half, double line) const {
        box(x - half, y - half, x + half, y - half + line);
        box(x - half, y + half - line, x + half, y + half);
        box(x - half, y - half, x - half + line, y + half);
        box(x + half - line, y - half, x + half, y + half);
    }
    void box(double x0d, double y0d, double x1d, double y1d) const {
        const int x0 = std::max(0, static_cast<int>(lround(x0d))), y0 = std::max(0, static_cast<int>(lround(y0d)));
        const int x1 = std::min(w, static_cast<int>(lround(x1d))), y1 = std::min(h, static_cast<int>(lround(y1d)));
        if (x1 > x0 && y1 > y0)
            v->push_back({{{x0, y0}, {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}}, 0, 1});
    }
    void clear(Rgb c) const {
        if (v->empty()) return;
        VkClearAttachment ca{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
        ca.clearValue.color = {{c.r, c.g, c.b, 1}};
        vkCmdClearAttachments(cmd, 1, &ca, static_cast<uint32_t>(v->size()), v->data());
        v->clear();
    }
};

struct Proj {
    double tl, tr, tu, td, w, h, ppd; // FOV tangents, size, px/deg at centre
    Quat inv;
    V3 pos;
    Proj(const XrView &view, int iw, int ih)
        : tl(tan(static_cast<double>(view.fov.angleLeft))), tr(tan(static_cast<double>(view.fov.angleRight))),
          tu(tan(static_cast<double>(view.fov.angleUp))), td(tan(static_cast<double>(view.fov.angleDown))), w(iw),
          h(ih), ppd(iw / ((tr - tl) / kDeg)), inv(conj(quat(view.pose.orientation))), pos(vec(view.pose.position)) {}
    bool px(V3 p, double &x, double &y) const {
        const V3 rel = qrot(inv, p - pos);
        if (rel.z >= -0.01) return false;
        x = (rel.x / -rel.z - tl) / (tr - tl) * w;
        y = (tu - rel.y / -rel.z) / (tu - td) * h;
        return true;
    }
};

void Scene::draw_dot(int e, const XrView &view) {
    const Proj pj(view, eye[e].w, eye[e].h);
    const Dot d = quick.now(t_disp);
    double cx = 0, cy = 0;
    if (!pj.px(target_point({d.yaw, d.pitch}, d.dist), cx, cy)) return;
    const bool bright = quick.bg() > 0.5F;
    Rgb colour{0.4F, 0.4F, 0.4F};
    if (quick.recording()) colour = bright ? Rgb{0.0F, 0.4F, 0.0F} : Rgb{0.1F, 0.9F, 0.1F};
    else if (quick.dot() >= 0) colour = accent(bright);
    const double size = std::clamp(kDotDeg * kDotDist / d.dist, kDotMinDeg, kDotMaxDeg);
    const int cxi = static_cast<int>(cx), cyi = static_cast<int>(cy);
    Rects rs{cmd, eye[e].w, eye[e].h, &rect_buf[0]};
    rs.add(cxi, cyi, std::max(1, static_cast<int>(size * pj.ppd / 2)));
    rs.clear(colour);
    const int r = std::max(1, static_cast<int>(kAimDeg * pj.ppd / 2));
    if (r < 2) rs.add(cxi, cyi, r);
    else // one-pixel rows of a disc
        for (int y = cyi - r; y < cyi + r; y++) {
            const double ym = y + 0.5 - cy;
            const int hw = static_cast<int>(lround(sqrt(std::max(0.0, static_cast<double>(r) * r - ym * ym))));
            rs.box(cxi - hw, y, cxi + hw, y + 1);
        }
    rs.clear({0, 0, 0});
}

void Scene::play_command(const std::string &c) {
    if (!opt.parse(c)) {
        if (mode == Mode::PLAY) mode = Mode::IDLE;
        return;
    }
    mode = Mode::PLAY;
    hist.clear();
    rec_on = trec.open();
    g_link.send(rec_on ? std::string("prec ok") : "prec no " + trec.why());
}

void Scene::play_gaze(bool valid, V3 g, int64_t st, double ts) {
    gaze_ok = valid;
    gaze_now = g;
    if (valid) hist.add(ts, g, st);
    else hist.expire(ts);
    EyeRecord r;
    if (trec.read(r)) {
        er = r;
        er_seen = ts;
    } else if (rec_on && ts - er_seen > 1 && ts - rec_retry > 1) { // reopen in case tracker restarted
        rec_retry = ts;
        trec.open();
    }
}

void Scene::draw_play(int e, const XrView &view, double ts) {
    const Proj pj(view, eye[e].w, eye[e].h);
    const bool bright = opt.bg == 2;
    Rects rs{cmd, eye[e].w, eye[e].h, &rect_buf[0]};
    if (opt.mode == PlayMode::DEPTH && rec_on) {
        draw_depth(pj, rs, bright, ts);
        return;
    }
    if (opt.tiles) draw_tiles(pj, rs, bright);
    if (opt.trail) draw_trail(pj, rs, bright, ts);
    if (opt.dot) draw_dot_ahead(pj, rs, bright);
    if (opt.eyes && er_fresh(ts)) draw_eyes(pj, rs);
    draw_cursor(pj, rs, bright);
}

void Scene::draw_cursor(const Proj &pj, Rects &rs, bool bright) const {
    double x = 0, y = 0;
    if (!gaze_ok || !pj.px(gaze_now * kPlayDist, x, y)) return;
    rs.frame(x, y, 0.8 * pj.ppd, std::max(2.0, 0.12 * pj.ppd));
    rs.clear(accent(bright));
}

void Scene::draw_tiles(const Proj &pj, Rects &rs, bool bright) const {
    const double edge = opt.tiles == 2 ? kTileBig : kTileSmall;
    const int on = tile_at(gaze_ok, yaw_of(gaze_now), pitch_of(gaze_now), edge / 2);
    double x = 0, y = 0;
    for (int i = 0; i < 9; i++) // tiles never overlap: idle ones in one clear, the active one in a second
        if (i != on && pj.px(target_point(kTargets[i], kPlayDist), x, y)) rs.add(x, y, edge / 2 * pj.ppd);
    rs.clear(idle(bright));
    if (on >= 0 && pj.px(target_point(kTargets[on], kPlayDist), x, y)) {
        rs.add(x, y, edge / 2 * pj.ppd);
        rs.clear(accent(bright));
    }
}

void Scene::draw_depth(const Proj &pj, Rects &rs, bool bright, double ts) const {
    const bool ahead = gaze_ok && fabs(yaw_of(gaze_now)) < kNearDeg && fabs(pitch_of(gaze_now)) < kNearDeg;
    const int pick = depth_pick(ahead && er_fresh(ts), er.dist());
    auto col = [&](int k) { return pick == k ? accent(bright) : idle(bright); };
    double x = 0, y = 0;
    if (pj.px(target_point({0, 0}, kFarM), x, y)) { // draw far before near frame
        rs.add(x, y, kFarDeg / 2 * pj.ppd);
        rs.clear(col(1));
    }
    if (pj.px(target_point({0, 0}, kNearM), x, y)) {
        rs.frame(x, y, kNearDeg / 2 * pj.ppd, 0.5 * pj.ppd);
        rs.clear(col(0));
    }
}

void Scene::draw_dot_ahead(const Proj &pj, Rects &rs, bool bright) {
    double x = 0, y = 0;
    if (!pj.px(target_point({0, 0}, kPlayDist), x, y)) return;
    rs.add(x, y, 0.4 * pj.ppd);
    rs.clear(bright ? Rgb{0.3F, 0.3F, 0.3F} : Rgb{0.9F, 0.9F, 0.9F});
    rs.add(x, y, std::max(1.0, kAimDeg / 2 * pj.ppd));
    rs.clear({0, 0, 0});
}

void Scene::draw_eyes(const Proj &pj, Rects &rs) const {
    auto ray = [&](double side, V3 dir, Rgb c) {
        double x = 0, y = 0;
        if (pj.px(V3{side * kHalfIpd, 0, 0} + dir * kPlayDist, x, y)) rs.add(x, y, 0.25 * pj.ppd);
        rs.clear(c);
    };
    ray(-1, er.l, {0.2F, 0.5F, 1.0F});
    ray(1, er.r, {1.0F, 0.3F, 0.3F});
}

void Scene::draw_trail(const Proj &pj, Rects &rs, bool bright, double ts) {
    Rects age[4] = {rs.with(rect_buf[1]), rs.with(rect_buf[2]), rs.with(rect_buf[3]), rs.with(rect_buf[4])};
    double x = 0, y = 0;
    for (const auto &p : hist.trail())
        if (pj.px(p.dir * kPlayDist, x, y))
            age[std::clamp(static_cast<int>((ts - p.t) / (kTrailS / 4)), 0, 3)].add(x, y, 0.12 * pj.ppd);
    for (int k = 0; k < 4; k++) {
        const float a = 0.25F + 0.25F * static_cast<float>(k);
        age[3 - k].clear(bright ? Rgb{1 - 0.6F * a, 1 - 0.7F * a, 1 - a} : Rgb{0.2F + 0.7F * a, 0.2F + 0.6F * a, 0.2F});
    }
}

} // namespace

int scene() { return Scene().run(); }

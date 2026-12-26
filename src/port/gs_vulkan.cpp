// SlyCooperDefinitive — backend Vulkan do GS: contexto, buffers e execução dos despachos.
//
// vulkan-1.dll é carregada em tempo de execução (sem biblioteca de importação no link); as funções
// usadas são lidas uma a uma. Buffers (bindings dos shaders em src/port/shaders):
//   0 VRAM do PS2, 4 MB por plano (ver SLY_SCALE em gs_common.glsl), local da GPU
//   1 arena, visível pela CPU: primitivas, parâmetros, listas por ladrilho e dados de envio
//   2 vagas de CLUT, 4096 x 256 cores
//   3 rascunho das cópias VRAM→VRAM, 16 MB por plano
//   4 quadro exibido composto (gs_display.comp), RGBA8
// Cada GsVkRun grava um buffer de comandos com os despachos em ordem (barreira de memória entre
// eles), envia e espera; opcionalmente copia a VRAM de volta para a CPU.
#include "port_gs_vulkan.h"
#include "port_host.h"
#include "port_overlay.h"
#include "port_video.h"
#include "port_window.h"

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <cstring>
#include <thread>
#include <vector>

namespace {

using uint = uint32_t;
#include "shaders/gs_layout.glsl"
#include "shaders/gs_fill.glsl"

const uint32_t kDrawSpv[] =
#include "gs_draw.comp.inc"
;
const uint32_t kDrawHdSpv[] =
#include "gs_draw_hd.comp.inc"
;
const uint32_t kUploadSpv[] =
#include "gs_upload.comp.inc"
;
const uint32_t kCopySpv[] =
#include "gs_copy.comp.inc"
;
const uint32_t kClutSpv[] =
#include "gs_clut.comp.inc"
;
const uint32_t kMovieSpv[] =
#include "gs_movie.comp.inc"
;
const uint32_t kSmoothSpv[] =
#include "gs_smooth.comp.inc"
;
const uint32_t kFinishSpv[] =
#include "gs_finish.comp.inc"
;
const uint32_t kOverlaySpv[] =
#include "gs_overlay.comp.inc"
;
const uint32_t kDisplaySpv[] =
#include "gs_display.comp.inc"
;
const uint32_t kFillVertSpv[] =
#include "gs_fill.vert.inc"
;
const uint32_t kFillSpv[] =
#include "gs_fill.frag.inc"
;
const uint32_t kFillHdSpv[] =
#include "gs_fill_hd.frag.inc"
;
const uint32_t kImportVertSpv[] =
#include "gs_import.vert.inc"
;
const uint32_t kImportSpv[] =
#include "gs_import.frag.inc"
;
const uint32_t kExportSpv[] =
#include "gs_export.comp.inc"
;
constexpr uint32_t kBindings = 5;
constexpr VkDeviceSize kPlaneBytes = 4u << 20;  // a VRAM do PS2; também o maior quadro de um plano (1M pixels)
uint32_t g_scaleX = 1, g_scaleY = 1;
bool g_exact = false;
uint32_t Planes() { return g_scaleX * g_scaleY; }
VkDeviceSize DisplayBytes() { return kPlaneBytes * Planes(); }
// Depois do quadro, no mesmo buffer: o quadro com acabamento (gs_finish.comp) e as imagens dos avisos (gs_overlay.comp).
constexpr VkDeviceSize kFinishBytes = 16u << 20, kOverlayBytes = VkDeviceSize(kPortOverlayMaxPixels) * 4;
VkDeviceSize HostBytes() { return std::max(DisplayBytes(), kFinishBytes); }

constexpr VkDeviceSize kScratchPlane = 16u << 20;
constexpr int kMaxPlanes = 16;
constexpr int kDefaultScaleX = 2, kDefaultScaleY = 4;  // 1280x896: a altura do PS2 (224 linhas) é a mais pobre

#define VK_FUNCS_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties)
#define VK_FUNCS_INSTANCE(X)                                                                                 \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)                      \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties)                       \
    X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateWin32SurfaceKHR) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define VK_FUNCS_DEVICE(X)                                                                                   \
    X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements)                \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateShaderModule)         \
    X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateComputePipelines) X(vkDestroyPipeline)                     \
    X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateCommandPool)   \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer)        \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch)                   \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCreateFence) X(vkResetFences) X(vkWaitForFences)          \
    X(vkQueueSubmit) X(vkDeviceWaitIdle) X(vkGetFenceStatus)          \
    X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) \
    X(vkDestroyImageView) X(vkCreateSampler) X(vkCmdCopyBufferToImage)                                       \
    X(vkCreateRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCreateGraphicsPipelines)         \
    X(vkDestroyShaderModule) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdDraw) X(vkCmdSetScissor) X(vkCmdSetViewport)    \
    X(vkCreatePipelineCache) X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCmdBlitImage) X(vkCmdClearColorImage) X(vkCreateSwapchainKHR)                \
    X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR)

#define DECLARE(name) PFN_##name name = nullptr;
VK_FUNCS_GLOBAL(DECLARE)
VK_FUNCS_INSTANCE(DECLARE)
VK_FUNCS_DEVICE(DECLARE)
#undef DECLARE
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
};

struct Context {
    bool ready = false;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    std::mutex queueLock;  // a fila é da thread do GS e da janela; quem precisa das duas travas pega shownLock antes
    uint32_t family = 0;
    VkPhysicalDeviceMemoryProperties memory{};
    char name[256] = "";
    Buffer vram, arena, cluts, scratch, readback, display;  // arena: na GPU (cópia do staging do envio)
    // Envios em voo: cada um com seu staging (a CPU escreve o próximo enquanto a GPU lê o anterior).
    struct Slot { Buffer staging; VkCommandBuffer commands = VK_NULL_HANDLE; VkFence fence = VK_NULL_HANDLE; bool busy = false;
                  VkQueryPool queries = VK_NULL_HANDLE; std::vector<uint8_t> marks; };
    static constexpr int kSlots = 6;
    Slot slots[kSlots];
    int nextSlot = 0;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipelines[kGsVkPipelineCount] = {};
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    // Quadros exibidos em voo: a thread do jogo envia, a da janela pega o mais novo já pronto.
    struct Shown { Buffer host, movie, overlay[2]; std::shared_ptr<const PortOverlayImage> overlayOf[2];  // movie: o quadro de vídeo que a CPU manda
                   VkCommandBuffer commands = VK_NULL_HANDLE; VkFence fence = VK_NULL_HANDLE;
                   uint64_t seq = 0; uint32_t w = 0, h = 0; bool inFlight = false;
                   bool sent = false;  // o comando pode ainda estar na placa (esperar a fence antes de regravar)
                   VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; uint32_t imageW = 0, imageH = 0; };  // para a apresentação direta
    static constexpr int kShown = 3;
    Shown shown[kShown];
    uint64_t shownSeq = 0, fetchedSeq = 0;
    std::mutex shownLock;
    Buffer photo;               // a foto a caminho, copiada do quadro photoSeq da vaga photoOf
    Shown* photoOf = nullptr;
    uint64_t photoSeq = 0;
    uint32_t photoW = 0, photoH = 0;
    std::atomic<uint32_t> pictureW{0}, pictureH{0};  // o tamanho da imagem na janela, para o filtro CRT
    VkPipeline displayPipeline = VK_NULL_HANDLE, smoothPipeline = VK_NULL_HANDLE, moviePipeline = VK_NULL_HANDLE, finishPipeline = VK_NULL_HANDLE, overlayPipeline = VK_NULL_HANDLE;
    // Apresentação direta (GsVkPresent): da thread da janela, menos `presenting`.
    bool canPresent = false;  // extensões ligadas no dispositivo
    bool canShare = false;    // VK_EXT_full_screen_exclusive: dá para proibir a tela cheia exclusiva
    std::atomic<bool> presenting{false};
    struct Swap {
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkSwapchainKHR chain = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
        VkExtent2D size{};
        std::vector<VkImage> images;
        std::vector<VkSemaphore> drawn;  // um por imagem
        VkCommandPool pool = VK_NULL_HANDLE;
        struct Frame { VkCommandBuffer commands = VK_NULL_HANDLE; VkFence fence = VK_NULL_HANDLE; VkSemaphore acquired = VK_NULL_HANDLE; };
        Frame frames[2];
        uint32_t next = 0;
    };
    Swap swap;
    // Texturas HD: conjunto 1 de gs_draw.comp. A memória vem de blocos grandes, com listas de pedaços livres por tamanho.
    bool wantTextures = false, textures = false;
    VkDescriptorSetLayout textureLayout = VK_NULL_HANDLE;
    VkDescriptorPool texturePool = VK_NULL_HANDLE;
    VkDescriptorSet textureSet = VK_NULL_HANDLE;
    VkPipelineLayout texturePipelineLayout = VK_NULL_HANDLE;
    struct Piece { VkDeviceMemory memory = VK_NULL_HANDLE; VkDeviceSize offset = 0; };
    struct Image { VkImage image = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; Piece piece; VkDeviceSize size = 0; };
    std::vector<Image> images;
    std::map<VkDeviceSize, std::vector<Piece>> freePieces;
    Piece block;
    VkDeviceSize heapBytes = 0;
    struct Upload { Buffer staging; VkCommandBuffer commands = VK_NULL_HANDLE; VkFence fence = VK_NULL_HANDLE; bool busy = false; };
    Upload uploads[4];
    // Desenho pelo circuito 3D (gs_fill): imagens em alta das telas do GS.
    bool fill = false;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkDescriptorSetLayout frameLayout = VK_NULL_HANDLE, imageLayout = VK_NULL_HANDLE;  // cor lida no desenho; imagem lida na volta
    VkDescriptorPool surfacePool = VK_NULL_HANDLE;
    VkPipelineLayout fillLayout = VK_NULL_HANDLE, importLayout = VK_NULL_HANDLE, exportLayout = VK_NULL_HANDLE;
    VkPipelineCache pipelineCache = VK_NULL_HANDLE;
    VkPipeline importColor = VK_NULL_HANDLE, importDepth = VK_NULL_HANDLE, exportPipeline = VK_NULL_HANDLE;
    std::map<uint32_t, VkPipeline> fillPipelines;  // por GsVkFillKey
    bool fillReady = false;  // os de kFillCommon já montados
    struct Surface { bool depth = false, fresh = true; uint32_t bw = 0, bp = 0; VkImage image = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE;
                     VkDeviceMemory memory = VK_NULL_HANDLE; VkDescriptorSet frame = VK_NULL_HANDLE, sampled = VK_NULL_HANDLE; };
    std::vector<Surface> surfaces;
    std::map<uint32_t, VkFramebuffer> framebuffers;  // cor | profundidade << 8
    uint32_t surfaceEpoch = 1;
};
Context c;

// SLY_GPU_TIME=1: tempo da GPU por tipo de trabalho (marca de tempo após cada despacho; as barreiras já os
// serializam). Tipos: os de GsVkPipeline, e kTimeArena para a cópia da lista.
constexpr uint32_t kTimeMarks = 2048, kTimeSnapshot = kGsVkPipelineCount, kTimeArena = kTimeSnapshot + 1, kTimeFill = kTimeArena + 1, kTimeExport = kTimeFill + 1, kTimeKinds = kTimeExport + 1;
double g_gpuPeriod = 1;
double g_gpuSeconds[kTimeKinds] = {};
uint64_t g_gpuCount[kTimeKinds] = {};
bool GpuTiming()
{
    static const bool on = [] { const char* v = std::getenv("SLY_GPU_TIME"); return v && v[0] == '1'; }();
    return on;
}

void CollectTimes(Context::Slot& slot)  // o envio da vaga já terminou
{
    if (slot.marks.empty()) return;
    static std::vector<uint64_t> t(kTimeMarks);
    const uint32_t n = uint32_t(slot.marks.size()) + 1;
    if (vkGetQueryPoolResults(c.device, slot.queries, 0, n, n * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
        for (uint32_t i = 1; i < n; i++) {
            g_gpuSeconds[slot.marks[i - 1]] += double(t[i] - t[i - 1]) * g_gpuPeriod * 1e-9;
            g_gpuCount[slot.marks[i - 1]]++;
        }
    slot.marks.clear();
}

// Tempo da thread do jogo parada esperando a GPU (fences), para o trace.
double g_waitSeconds = 0;
void WaitFence(VkFence* fence)
{
    if (vkGetFenceStatus(c.device, *fence) == VK_SUCCESS) return;
    const auto t0 = std::chrono::steady_clock::now();
    vkWaitForFences(c.device, 1, fence, VK_TRUE, UINT64_MAX);
    g_waitSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

bool Fail(const char* what, VkResult r)
{
    std::fprintf(stderr, "[vulkan] %s falhou (%d)\n", what, int(r));
    return false;
}

int FindMemory(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < c.memory.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (c.memory.memoryTypes[i].propertyFlags & want) == want) return int(i);
    return -1;
}

bool CreateBuffer(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible)
{
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult r = vkCreateBuffer(c.device, &info, nullptr, &b.buffer);
    if (r != VK_SUCCESS) return Fail("vkCreateBuffer", r);
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(c.device, b.buffer, &req);
    int type = -1;
    if (hostVisible) {
        type = FindMemory(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                  VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (type < 0) type = FindMemory(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    } else {
        type = FindMemory(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }
    if (type < 0) return Fail("tipo de memória", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = uint32_t(type);
    r = vkAllocateMemory(c.device, &alloc, nullptr, &b.memory);
    if (r != VK_SUCCESS) return Fail("vkAllocateMemory", r);
    vkBindBufferMemory(c.device, b.buffer, b.memory, 0);
    if (hostVisible) vkMapMemory(c.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped);
    b.size = size;
    return true;
}

void DestroyBuffer(Buffer& b)
{
    if (b.buffer) vkDestroyBuffer(c.device, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(c.device, b.memory, nullptr);
    b = Buffer{};
}

void WriteDescriptors()
{
    VkDescriptorBufferInfo infos[kBindings] = {
        {c.vram.buffer, 0, VK_WHOLE_SIZE}, {c.arena.buffer, 0, VK_WHOLE_SIZE},
        {c.cluts.buffer, 0, VK_WHOLE_SIZE}, {c.scratch.buffer, 0, VK_WHOLE_SIZE},
        {c.display.buffer, 0, VK_WHOLE_SIZE},
    };
    VkWriteDescriptorSet writes[kBindings];
    for (uint32_t i = 0; i < kBindings; i++) {
        writes[i] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstSet = c.set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &infos[i];
    }
    vkUpdateDescriptorSets(c.device, kBindings, writes, 0, nullptr);
}

bool CreatePipeline(VkPipeline& out, const uint32_t* code, size_t bytes, VkPipelineLayout layout = VK_NULL_HANDLE,
                    bool screen = false)
{
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = code;
    VkShaderModule module;
    VkResult r = vkCreateShaderModule(c.device, &info, nullptr, &module);
    if (r != VK_SUCCESS) return Fail("vkCreateShaderModule", r);
    VkComputePipelineCreateInfo pipe{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipe.stage = VkPipelineShaderStageCreateInfo{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    pipe.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipe.stage.module = module;
    pipe.stage.pName = "main";
    pipe.layout = layout ? layout : c.pipelineLayout;
    const VkSpecializationMapEntry entries[4] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}, {3, 12, 4}};
    const uint32_t scale[4] = {g_scaleX, g_scaleY, g_exact ? 1u : 0u, screen ? 1u : 0u};
    const VkSpecializationInfo spec{4, entries, sizeof scale, scale};
    pipe.stage.pSpecializationInfo = &spec;
    r = vkCreateComputePipelines(c.device, VK_NULL_HANDLE, 1, &pipe, nullptr, &out);
    if (r != VK_SUCCESS) return Fail("vkCreateComputePipelines", r);
    return true;
}

std::atomic<uint32_t> g_wanted{uint32_t(kDefaultScaleX) | uint32_t(kDefaultScaleY) << 8};

void ChooseScale(uint32_t maxRange)
{
    int x = 1, y = 1;
    GsVkWantedScale(&x, &y);
    while (uint64_t(x) * y * kScratchPlane > maxRange && x * y > 1) (x >= y ? x : y) /= 2;
    g_scaleX = uint32_t(x);
    g_scaleY = uint32_t(y);
}

// O que depende da resolução interna: os buffers com uma cópia por plano e os shaders (constantes de especialização).
bool CreateScaled()
{
    const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkBufferUsageFlags xfer = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!CreateBuffer(c.vram, kPlaneBytes * Planes(), storage | xfer, false)) return false;
    if (!CreateBuffer(c.scratch, kScratchPlane * Planes(), storage | xfer, false)) return false;
    if (!CreateBuffer(c.display, DisplayBytes() + kFinishBytes + 2 * kOverlayBytes, storage | xfer, false)) return false;
    return true;
}

// As duas variantes do desenho: a geral e a dos formatos comuns (kScreen em gs_draw.comp).
bool CreateDraw(VkPipeline& all, VkPipeline& screen, bool hd)
{
    const uint32_t* code = hd ? kDrawHdSpv : kDrawSpv;
    const size_t bytes = hd ? sizeof kDrawHdSpv : sizeof kDrawSpv;
    const VkPipelineLayout layout = hd ? c.texturePipelineLayout : c.pipelineLayout;
    return CreatePipeline(all, code, bytes, layout) && CreatePipeline(screen, code, bytes, layout, true);
}

bool CreateFillPipelines();
bool CreatePipelines()
{
    if (!CreateDraw(c.pipelines[kGsVkDraw], c.pipelines[kGsVkDrawScreen], c.textures)) return false;
    if (!CreatePipeline(c.pipelines[kGsVkUpload], kUploadSpv, sizeof kUploadSpv)) return false;
    if (!CreatePipeline(c.pipelines[kGsVkCopy], kCopySpv, sizeof kCopySpv)) return false;
    if (!CreatePipeline(c.pipelines[kGsVkClut], kClutSpv, sizeof kClutSpv)) return false;
    if (!CreatePipeline(c.displayPipeline, kDisplaySpv, sizeof kDisplaySpv)) return false;
    if (!CreatePipeline(c.smoothPipeline, kSmoothSpv, sizeof kSmoothSpv)) return false;
    if (!CreatePipeline(c.moviePipeline, kMovieSpv, sizeof kMovieSpv)) return false;
    if (!CreatePipeline(c.finishPipeline, kFinishSpv, sizeof kFinishSpv)) return false;
    if (!CreatePipeline(c.overlayPipeline, kOverlaySpv, sizeof kOverlaySpv)) return false;
    if (c.fillLayout && c.fill && !CreateFillPipelines()) return false;  // na abertura é InitFill quem os cria
    return true;
}

void DestroyFill();

void DestroyShownImage(Context::Shown& sh)
{
    if (sh.image) vkDestroyImage(c.device, sh.image, nullptr);
    if (sh.memory) vkFreeMemory(c.device, sh.memory, nullptr);
    sh.image = VK_NULL_HANDLE;
    sh.memory = VK_NULL_HANDLE;
    sh.imageW = sh.imageH = 0;
}

void WaitIdle()
{
    std::lock_guard<std::mutex> lock(c.queueLock);
    vkDeviceWaitIdle(c.device);
}

void DestroyScaled()
{
    DestroyFill();
    DestroyBuffer(c.vram);
    DestroyBuffer(c.scratch);
    DestroyBuffer(c.display);
    for (auto& sh : c.shown) { DestroyBuffer(sh.host); DestroyBuffer(sh.movie); for (int i = 0; i < 2; i++) { DestroyBuffer(sh.overlay[i]); sh.overlayOf[i] = nullptr; } DestroyShownImage(sh); sh.sent = false; }
    for (auto& p : c.pipelines) { if (p) vkDestroyPipeline(c.device, p, nullptr); p = VK_NULL_HANDLE; }
    if (c.displayPipeline) vkDestroyPipeline(c.device, c.displayPipeline, nullptr);
    c.displayPipeline = VK_NULL_HANDLE;
    if (c.smoothPipeline) vkDestroyPipeline(c.device, c.smoothPipeline, nullptr);
    c.smoothPipeline = VK_NULL_HANDLE;
    if (c.moviePipeline) vkDestroyPipeline(c.device, c.moviePipeline, nullptr);
    c.moviePipeline = VK_NULL_HANDLE;
    for (VkPipeline* p : {&c.finishPipeline, &c.overlayPipeline}) { if (*p) vkDestroyPipeline(c.device, *p, nullptr); *p = VK_NULL_HANDLE; }
    DestroyBuffer(c.photo);
    c.photoOf = nullptr;
}

constexpr VkDeviceSize kTextureBlock = 64u << 20, kTextureStaging = 16u << 20;

// Recursos que as texturas HD pedem da placa; sem eles o jogo segue com as originais.
bool TexturesSupported()
{
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f.pNext = &f12;
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(c.physical, &p);
    if (p.apiVersion < VK_API_VERSION_1_2) return false;
    vkGetPhysicalDeviceFeatures2(c.physical, &f);
    return f.features.textureCompressionBC && f.features.samplerAnisotropy && f12.shaderSampledImageArrayNonUniformIndexing &&
           f12.runtimeDescriptorArray && f12.descriptorBindingPartiallyBound && f12.descriptorBindingSampledImageUpdateAfterBind &&
           f12.descriptorBindingUpdateUnusedWhilePending;
}

bool InitTextures(const VkCommandBufferAllocateInfo& cba, const VkFenceCreateInfo& fci)
{
    VkSampler samplers[4];
    for (uint32_t i = 0; i < 4; i++) {
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        si.addressModeU = i & 1 ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeV = i & 2 ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        si.anisotropyEnable = VK_TRUE;
        si.maxAnisotropy = 8.0f;
        si.maxLod = VK_LOD_CLAMP_NONE;
        const VkResult r = vkCreateSampler(c.device, &si, nullptr, &samplers[i]);
        if (r != VK_SUCCESS) return Fail("vkCreateSampler", r);
    }
    VkDescriptorSetLayoutBinding b[2] = {};
    b[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    b[0].descriptorCount = 4;
    b[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    b[0].pImmutableSamplers = samplers;
    b[1].binding = 1;
    b[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    b[1].descriptorCount = kGsVkTextures;
    b[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorBindingFlags flags[2] = {0, VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                                                      VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT};
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    fi.bindingCount = 2;
    fi.pBindingFlags = flags;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext = &fi;
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    li.bindingCount = 2;
    li.pBindings = b;
    VkResult r = vkCreateDescriptorSetLayout(c.device, &li, nullptr, &c.textureLayout);
    if (r != VK_SUCCESS) return Fail("layout das texturas", r);
    const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_SAMPLER, 4}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kGsVkTextures}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    pi.maxSets = 1;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    r = vkCreateDescriptorPool(c.device, &pi, nullptr, &c.texturePool);
    if (r != VK_SUCCESS) return Fail("descritores das texturas", r);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = c.texturePool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &c.textureLayout;
    r = vkAllocateDescriptorSets(c.device, &ai, &c.textureSet);
    if (r != VK_SUCCESS) return Fail("descritores das texturas", r);
    const VkDescriptorSetLayout sets[2] = {c.setLayout, c.textureLayout};
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 64};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 2;
    pli.pSetLayouts = sets;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &range;
    r = vkCreatePipelineLayout(c.device, &pli, nullptr, &c.texturePipelineLayout);
    if (r != VK_SUCCESS) return Fail("vkCreatePipelineLayout", r);
    VkPipeline draw = VK_NULL_HANDLE, drawScreen = VK_NULL_HANDLE;
    if (!CreateDraw(draw, drawScreen, true)) return false;
    for (auto& u : c.uploads) {
        if (!CreateBuffer(u.staging, kTextureStaging, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) return false;
        vkAllocateCommandBuffers(c.device, &cba, &u.commands);
        vkCreateFence(c.device, &fci, nullptr, &u.fence);
    }
    c.pipelines[kGsVkDraw] = draw;
    c.pipelines[kGsVkDrawScreen] = drawScreen;
    c.images.resize(kGsVkTextures);
    for (uint32_t i = 0; i < c.memory.memoryHeapCount; i++)
        if (c.memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) c.heapBytes = std::max(c.heapBytes, c.memory.memoryHeaps[i].size);
    return true;
}

// ---------------------------------------------------------------- circuito 3D

bool CreateModule(VkShaderModule& out, const uint32_t* code, size_t bytes)
{
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = code;
    const VkResult r = vkCreateShaderModule(c.device, &info, nullptr, &out);
    return r == VK_SUCCESS || Fail("vkCreateShaderModule", r);
}

bool CreateFillPipeline(VkPipeline& out, uint32_t key, bool import)
{
    const bool color = key & kFillColor, alpha = key & kFillAlpha, zWrite = key & kFillZWrite;
    const uint32_t alphaPass = (key >> kFillAlphaShift) & 3, ztst = (key >> kFillZShift) & 3, weight = (key >> kFillWeightShift) & 3;
    // Só profundidade, sem teste que dependa do pixel: não precisa do programa de pixel.
    const bool pixels = import || color || alpha || alphaPass || (key & kFillDestAlpha);
    VkShaderModule modules[2] = {};
    if (!CreateModule(modules[0], import ? kImportVertSpv : kFillVertSpv, import ? sizeof kImportVertSpv : sizeof kFillVertSpv)) return false;
    const uint32_t* code = import ? kImportSpv : c.textures ? kFillHdSpv : kFillSpv;
    const size_t bytes = import ? sizeof kImportSpv : c.textures ? sizeof kFillHdSpv : sizeof kFillSpv;
    if (pixels && !CreateModule(modules[1], code, bytes)) return false;
    VkSpecializationMapEntry entries[7];
    for (uint32_t i = 0; i < 7; i++) entries[i] = {i, i * 4, 4};
    const uint32_t values[7] = {g_scaleX, g_scaleY, 0, key & kFillGeneral ? 0u : 1u, key & kFillQuads ? 1u : 0u, alphaPass, (key & kFillDestTest ? 1u : 0u) | (key & kFillDestWeight ? 2u : 0u)};
    const VkSpecializationInfo spec{7, entries, sizeof values, values};
    VkPipelineShaderStageCreateInfo stages[2] = {};
    for (int i = 0; i < 2; i++) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = modules[i];
        stages[i].pName = "main";
        stages[i].pSpecializationInfo = &spec;
    }
    VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo view{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    view.viewportCount = view.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multi{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multi.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = zWrite || ztst;
    depth.depthWriteEnable = zWrite;
    depth.depthCompareOp = ztst == 0 ? VK_COMPARE_OP_ALWAYS : ztst == 1 ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_GREATER;
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = (key & kFillBlend) != 0;
    blend.srcColorBlendFactor = key & kFillScale ? VK_BLEND_FACTOR_DST_COLOR : VK_BLEND_FACTOR_ONE;
    const VkBlendFactor factors[4] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR};
    blend.dstColorBlendFactor = factors[weight];
    blend.colorBlendOp = key & kFillSubtract ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = (color ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT : 0) | (alpha ? VK_COLOR_COMPONENT_A_BIT : 0);
    VkPipelineColorBlendStateCreateInfo blends{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blends.attachmentCount = 1;
    blends.pAttachments = &blend;
    const VkDynamicState dynamics[2] = {VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_VIEWPORT};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamics;
    VkGraphicsPipelineCreateInfo pipe{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipe.stageCount = pixels ? 2 : 1;
    pipe.pStages = stages;
    pipe.pVertexInputState = &vertex;
    pipe.pInputAssemblyState = &assembly;
    pipe.pViewportState = &view;
    pipe.pRasterizationState = &raster;
    pipe.pMultisampleState = &multi;
    pipe.pDepthStencilState = &depth;
    pipe.pColorBlendState = &blends;
    pipe.pDynamicState = &dynamic;
    pipe.layout = import ? c.importLayout : c.fillLayout;
    pipe.renderPass = c.renderPass;
    const VkResult r = vkCreateGraphicsPipelines(c.device, c.pipelineCache, 1, &pipe, nullptr, &out);
    for (VkShaderModule m : modules) if (m) vkDestroyShaderModule(c.device, m, nullptr);
    return r == VK_SUCCESS || Fail("vkCreateGraphicsPipelines", r);
}

VkPipeline FillPipeline(uint32_t key)
{
    VkPipeline& p = c.fillPipelines[key];
    if (!p) {
        const auto t0 = std::chrono::steady_clock::now();
        CreateFillPipeline(p, key, false);
        // Montado no meio do jogo trava o quadro: a chave que aparecer aqui deve ir para kFillCommon.
        static const bool log = std::getenv("SLY_HITCH") != nullptr;
        if (log && c.fillReady) std::fprintf(stderr, "[atraso] pipeline %05X montado durante o jogo: %.0f ms\n", key,
                                              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    return p;
}

// Os estados que o jogo usa (censo das fases), montados na abertura para não travar no meio da partida.
constexpr uint32_t Fill(uint32_t flags, uint32_t alphaPass, uint32_t ztst, uint32_t weight)
{
    return flags | alphaPass << kFillAlphaShift | ztst << kFillZShift | weight << kFillWeightShift;
}
constexpr uint32_t kFillAll = kFillColor | kFillAlpha;
constexpr uint32_t kFillCommon[] = {
    Fill(kFillColor | kFillBlend, 0, 1, 1), Fill(kFillColor | kFillBlend, 0, 1, 3), Fill(kFillColor | kFillBlend | kFillDestAlpha | kFillDestTest, 0, 1, 3),
    Fill(kFillColor | kFillBlend | kFillDestAlpha | kFillDestWeight, 0, 1, 2),
    Fill(kFillAll | kFillBlend | kFillZWrite, 0, 2, 3), Fill(kFillAll | kFillBlend | kFillZWrite, 1, 2, 3), Fill(kFillAll | kFillBlend, 2, 2, 3),
    Fill(kFillAll | kFillBlend | kFillZWrite, 1, 2, 1), Fill(kFillAll | kFillBlend, 2, 2, 1), Fill(kFillAll | kFillBlend | kFillZWrite, 0, 2, 1),
    Fill(kFillAll | kFillBlend | kFillZWrite | kFillDestAlpha | kFillDestTest, 0, 2, 3), Fill(kFillAll | kFillBlend | kFillZWrite | kFillDestAlpha | kFillDestTest, 0, 2, 1),
    Fill(kFillAll | kFillZWrite, 0, 2, 0), Fill(kFillAll | kFillZWrite, 0, 1, 0),
    Fill(kFillAll | kFillBlend, 0, 0, 3), Fill(kFillAll | kFillBlend, 0, 0, 1), Fill(kFillAll, 0, 0, 0), Fill(kFillZWrite, 0, 0, 0), Fill(kFillZWrite, 0, 2, 0),
    Fill(kFillQuads | kFillAll | kFillBlend, 0, 0, 3), Fill(kFillQuads | kFillAll | kFillBlend | kFillGeneral, 0, 0, 3), Fill(kFillQuads | kFillZWrite, 0, 0, 0),
    Fill(kFillQuads | kFillAll | kFillBlend | kFillZWrite, 0, 2, 3), Fill(kFillQuads | kFillAll | kFillBlend, 0, 2, 3), Fill(kFillQuads | kFillZWrite, 0, 2, 0), Fill(kFillQuads | kFillAll | kFillZWrite, 0, 0, 0),
    // Achados com as 46 fases em 3x5; o de kFillScale levava 100 ms na primeira vez (fase 9).
    Fill(kFillColor | kFillBlend | kFillDestAlpha | kFillDestTest | kFillScale, 0, 1, 1),
    Fill(kFillAll | kFillBlend | kFillDestAlpha | kFillDestTest, 0, 2, 3), Fill(kFillAll | kFillBlend | kFillDestAlpha | kFillDestTest, 0, 2, 1),
    Fill(kFillColor | kFillBlend, 2, 2, 3), Fill(kFillAll | kFillBlend, 0, 2, 1), Fill(kFillAlpha | kFillBlend, 0, 2, 1), Fill(kFillAlpha | kFillBlend, 0, 1, 1),
    Fill(kFillAll | kFillBlend | kFillZWrite, 1, 2, 0), Fill(kFillAll | kFillBlend | kFillZWrite, 0, 2, 0), Fill(kFillAll | kFillBlend, 0, 0, 0),
    // Achados em 16:9, andando e lutando (dois deles travavam a fase 40 por 220 ms na primeira vez).
    Fill(kFillQuads | kFillAll, 0, 0, 0), Fill(kFillGeneral | kFillAll | kFillBlend, 0, 0, 3), Fill(kFillQuads | kFillAlpha | kFillBlend, 0, 0, 1),
    Fill(kFillAlpha | kFillBlend, 0, 0, 1), Fill(kFillColor | kFillDestAlpha | kFillDestTest, 0, 0, 0),
    Fill(kFillQuads | kFillGeneral | kFillColor | kFillBlend | kFillDestAlpha | kFillDestTest, 0, 0, 3),
    Fill(kFillQuads | kFillZWrite | kFillDestAlpha | kFillDestTest, 0, 0, 0), Fill(kFillQuads | kFillAll | kFillBlend | kFillZWrite, 0, 0, 1),
    Fill(kFillAll | kFillBlend | kFillZWrite, 0, 0, 3), Fill(kFillQuads | kFillAll | kFillBlend | kFillZWrite, 0, 0, 3),
};

bool CreateFillPipelines()
{
    if (!CreateFillPipeline(c.importColor, kFillAll, true) || !CreateFillPipeline(c.importDepth, kFillZWrite, true)) return false;
    if (!CreatePipeline(c.exportPipeline, kExportSpv, sizeof kExportSpv, c.exportLayout)) return false;
    c.fillReady = false;
    // Sem nada guardado pelo driver cada um leva ~100 ms (primeira abertura, resolução nova): em paralelo. As vagas do mapa
    // são criadas antes; cada thread só escreve nas suas.
    std::vector<std::pair<uint32_t, VkPipeline*>> missing;
    for (uint32_t key : kFillCommon) if (VkPipeline& p = c.fillPipelines[key]; !p) missing.emplace_back(key, &p);
    std::atomic<size_t> next{0};
    std::atomic<bool> ok{true};
    auto work = [&] { for (size_t i; (i = next++) < missing.size();) if (!CreateFillPipeline(*missing[i].second, missing[i].first, false)) ok = false; };
    std::vector<std::thread> helpers;
    for (unsigned n = std::min(4u, std::thread::hardware_concurrency() / 2); n > 1; n--) helpers.emplace_back(work);
    work();
    for (std::thread& t : helpers) t.join();
    if (!ok) return false;
    c.fillReady = true;
    return true;
}

void DestroyFill()
{
    for (auto& [key, f] : c.framebuffers) vkDestroyFramebuffer(c.device, f, nullptr);
    c.framebuffers.clear();
    for (auto& s : c.surfaces) {
        if (s.view) vkDestroyImageView(c.device, s.view, nullptr);
        if (s.image) vkDestroyImage(c.device, s.image, nullptr);
        if (s.memory) vkFreeMemory(c.device, s.memory, nullptr);
        s.view = VK_NULL_HANDLE; s.image = VK_NULL_HANDLE; s.memory = VK_NULL_HANDLE;
    }
    for (auto& [key, p] : c.fillPipelines) if (p) vkDestroyPipeline(c.device, p, nullptr);
    c.fillPipelines.clear();
    for (VkPipeline* p : {&c.importColor, &c.importDepth, &c.exportPipeline}) { if (*p) vkDestroyPipeline(c.device, *p, nullptr); *p = VK_NULL_HANDLE; }
    c.surfaceEpoch++;
}

constexpr uint32_t kMaxSurfaces = 8;

bool InitFill()
{
    for (VkFormat f : {VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT}) {
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(c.physical, f, &p);
        const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if ((p.optimalTilingFeatures & need) == need) { c.depthFormat = f; break; }
    }
    if (!c.depthFormat) return false;
    VkAttachmentDescription at[2] = {};
    for (int i = 0; i < 2; i++) {
        at[i].format = i ? c.depthFormat : VK_FORMAT_R8G8B8A8_UNORM;
        at[i].samples = VK_SAMPLE_COUNT_1_BIT;
        at[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        at[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        at[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[i].initialLayout = at[i].finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_GENERAL}, depth{1, VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &color;
    sub.pDepthStencilAttachment = &depth;
    sub.inputAttachmentCount = 1;
    sub.pInputAttachments = &color;  // o teste do alfa de destino lê a cor já desenhada
    VkSubpassDependency self{};
    self.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    self.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    self.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    self.dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    self.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 2;
    rp.pAttachments = at;
    rp.subpassCount = 1;
    rp.pSubpasses = &sub;
    rp.dependencyCount = 1;
    rp.pDependencies = &self;
    VkResult r = vkCreateRenderPass(c.device, &rp, nullptr, &c.renderPass);
    if (r != VK_SUCCESS) return Fail("vkCreateRenderPass", r);
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetLayoutBinding b{};
        b.descriptorType = i ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        b.descriptorCount = 1;
        b.stageFlags = i ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 1;
        li.pBindings = &b;
        r = vkCreateDescriptorSetLayout(c.device, &li, nullptr, i ? &c.imageLayout : &c.frameLayout);
        if (r != VK_SUCCESS) return Fail("vkCreateDescriptorSetLayout", r);
    }
    const VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, kMaxSurfaces}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxSurfaces}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = kMaxSurfaces * 2;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = ps;
    r = vkCreateDescriptorPool(c.device, &pi, nullptr, &c.surfacePool);
    if (r != VK_SUCCESS) return Fail("vkCreateDescriptorPool", r);
    c.surfaces.resize(kMaxSurfaces);  // os conjuntos ficam; as imagens são criadas quando o jogo usa
    for (auto& s : c.surfaces) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = c.surfacePool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &c.frameLayout;
        r = vkAllocateDescriptorSets(c.device, &ai, &s.frame);
        ai.pSetLayouts = &c.imageLayout;
        if (r == VK_SUCCESS) r = vkAllocateDescriptorSets(c.device, &ai, &s.sampled);
        if (r != VK_SUCCESS) return Fail("vkAllocateDescriptorSets", r);
    }
    auto layout = [&](VkPipelineLayout& out, std::initializer_list<VkDescriptorSetLayout> sets, VkShaderStageFlags stages) {
        const VkPushConstantRange range{stages, 0, 32};
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = uint32_t(sets.size());
        li.pSetLayouts = sets.begin();
        li.pushConstantRangeCount = 1;
        li.pPushConstantRanges = &range;
        const VkResult rl = vkCreatePipelineLayout(c.device, &li, nullptr, &out);
        return rl == VK_SUCCESS || Fail("vkCreatePipelineLayout", rl);
    };
    const VkShaderStageFlags both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    if (!(c.textures ? layout(c.fillLayout, {c.setLayout, c.frameLayout, c.textureLayout}, both) : layout(c.fillLayout, {c.setLayout, c.frameLayout}, both))) return false;
    if (!layout(c.importLayout, {c.setLayout}, both) || !layout(c.exportLayout, {c.setLayout, c.imageLayout}, VK_SHADER_STAGE_COMPUTE_BIT)) return false;
    VkPipelineCacheCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    vkCreatePipelineCache(c.device, &pc, nullptr, &c.pipelineCache);
    return CreateFillPipelines();
}

VkExtent2D SurfaceSize(const Context::Surface& s) { return {s.bw * 64 * g_scaleX, kFillRows * g_scaleY}; }

VkFramebuffer Framebuffer(uint32_t color, uint32_t depth)
{
    VkFramebuffer& f = c.framebuffers[color | depth << 8];
    if (f) return f;
    const VkImageView views[2] = {c.surfaces[color].view, c.surfaces[depth].view};
    VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fi.renderPass = c.renderPass;
    fi.attachmentCount = 2;
    fi.pAttachments = views;
    const VkExtent2D size = SurfaceSize(c.surfaces[color]);
    fi.width = size.width;
    fi.height = size.height;
    fi.layers = 1;
    const VkResult r = vkCreateFramebuffer(c.device, &fi, nullptr, &f);
    if (r != VK_SUCCESS) Fail("vkCreateFramebuffer", r);
    return f;
}

// Grava no buffer de comandos as operações do circuito 3D de um envio.
struct FillRecorder {
    VkCommandBuffer cb;
    bool inside = false, bound = false, readsDest = false;
    uint32_t color = 0, depth = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
    uint32_t constants[7] = {};
    int32_t scissor[4] = {-1, -1, -1, -1};

    void Begin(uint32_t colorAt, uint32_t depthAt)
    {
        End();
        color = colorAt;
        depth = depthAt;
        for (uint32_t i : {color, depth}) {
            Context::Surface& s = c.surfaces[i];
            if (!s.fresh) continue;
            s.fresh = false;
            VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            ib.dstAccessMask = s.depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                                       : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib.image = s.image;
            ib.subresourceRange = {VkImageAspectFlags(!s.depth ? VK_IMAGE_ASPECT_COLOR_BIT : c.depthFormat == VK_FORMAT_D24_UNORM_S8_UINT ?
                                   VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT), 0, 1, 0, 1};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                 VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
        }
        VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        bi.renderPass = c.renderPass;
        bi.framebuffer = Framebuffer(color, depth);
        bi.renderArea.extent = SurfaceSize(c.surfaces[color]);
        vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport viewport{0, 0, float(bi.renderArea.extent.width), float(bi.renderArea.extent.height), 0, 1};
        vkCmdSetViewport(cb, 0, 1, &viewport);
        inside = true;
        bound = readsDest = false;
        pipeline = VK_NULL_HANDLE;
        scissor[0] = -1;
    }
    bool End()
    {
        if (!inside) return false;
        vkCmdEndRenderPass(cb);
        inside = false;
        return true;
    }
    void Scissor(const uint32_t* box)  // em pixels do PS2, inclusivo
    {
        const int32_t s[4] = {int32_t(box[0]), int32_t(box[1]), int32_t(box[2]), int32_t(box[3])};
        if (!std::memcmp(s, scissor, sizeof s)) return;
        std::memcpy(scissor, s, sizeof s);
        const VkRect2D rect{{int32_t(s[0] * g_scaleX), int32_t(s[1] * g_scaleY)}, {uint32_t(s[2] - s[0] + 1) * g_scaleX, uint32_t(s[3] - s[1] + 1) * g_scaleY}};
        vkCmdSetScissor(cb, 0, 1, &rect);
    }
    void Import(const uint32_t* push)
    {
        pipeline = VK_NULL_HANDLE;
        bound = false;
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, push[0] ? c.importDepth : c.importColor);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c.importLayout, 0, 1, &c.set, 0, nullptr);
        const uint32_t k[8] = {push[1], push[2], push[0]};
        vkCmdPushConstants(cb, c.importLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, k);
        Scissor(push + 3);
        vkCmdDraw(cb, 3, 1, 0, 0);
        readsDest = false;
    }
    void Fill(const uint32_t* push)
    {
        const VkPipeline want = FillPipeline(push[0]);
        if (!want) return;
        const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        if (want != pipeline) { pipeline = want; vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, want); }
        const uint32_t k[8] = {push[3], push[4]};
        if (!bound) {
            const VkDescriptorSet sets[3] = {c.set, c.surfaces[color].frame, c.textureSet};
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, c.fillLayout, 0, c.textures ? 3 : 2, sets, 0, nullptr);
        }
        if (!bound || std::memcmp(k, constants, 8)) {
            std::memcpy(constants, k, 8);
            vkCmdPushConstants(cb, c.fillLayout, stages, 0, 32, k);
        }
        bound = true;
        if (push[0] & kFillDestAlpha) {
            if (!readsDest) {  // o que já foi desenhado no passe tem de estar visível para a leitura
                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                mb.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                mb.dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
                vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &mb, 0, nullptr, 0, nullptr);
                readsDest = true;
            }
        }
        if (push[0] & kFillAlpha) readsDest = false;
        Scissor(push + 5);
        vkCmdDraw(cb, push[2], 1, push[1], 0);
    }
};

bool InitInner()
{
    HMODULE dll = LoadLibraryA("vulkan-1.dll");
    if (!dll) { std::fprintf(stderr, "[vulkan] vulkan-1.dll não encontrada\n"); return false; }
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(dll, "vkGetInstanceProcAddr")));
    if (!vkGetInstanceProcAddr) return false;
#define LOAD_GLOBAL(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(nullptr, #name));
    VK_FUNCS_GLOBAL(LOAD_GLOBAL)
#undef LOAD_GLOBAL
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "SlyCooperDefinitive";
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    // Para mostrar direto na janela (GsVkPresent); sem elas o quadro vai pelo SDL.
    const char* surfaceExtensions[3] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME};
    uint32_t extensionCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, nullptr);
    std::vector<VkExtensionProperties> extensions(extensionCount);
    vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, extensions.data());
    auto hasExtension = [&](const char* name) {
        return std::any_of(extensions.begin(), extensions.end(), [&](const VkExtensionProperties& e) { return !std::strcmp(e.extensionName, name); });
    };
    c.canPresent = hasExtension(surfaceExtensions[0]) && hasExtension(surfaceExtensions[1]);
    c.canShare = c.canPresent && hasExtension(surfaceExtensions[2]);
    if (c.canPresent) { ici.enabledExtensionCount = c.canShare ? 3 : 2; ici.ppEnabledExtensionNames = surfaceExtensions; }
    VkResult r = vkCreateInstance(&ici, nullptr, &c.instance);
    if (r != VK_SUCCESS) return Fail("vkCreateInstance", r);
#define LOAD_INSTANCE(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(c.instance, #name));
    VK_FUNCS_INSTANCE(LOAD_INSTANCE)
#undef LOAD_INSTANCE
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(c.instance, &count, nullptr);
    if (!count) { std::fprintf(stderr, "[vulkan] nenhuma GPU com Vulkan (driver de 32 bits?)\n"); return false; }
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(c.instance, &count, devices.data());
    int best = -1, bestScore = -1;
    for (uint32_t i = 0; i < count; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(devices[i], &p);
        VkPhysicalDeviceFeatures f;
        vkGetPhysicalDeviceFeatures(devices[i], &f);
        if (!f.shaderInt64) continue;
        const int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 0;
        if (score > bestScore) { best = int(i); bestScore = score; }
    }
    if (best < 0) { std::fprintf(stderr, "[vulkan] nenhuma GPU com shaderInt64\n"); return false; }
    c.physical = devices[size_t(best)];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(c.physical, &props);
    std::snprintf(c.name, sizeof c.name, "%s", props.deviceName);
    g_gpuPeriod = props.limits.timestampPeriod;
    vkGetPhysicalDeviceMemoryProperties(c.physical, &c.memory);
    ChooseScale(props.limits.maxStorageBufferRange);
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(c.physical, &families, nullptr);
    std::vector<VkQueueFamilyProperties> fam(families);
    vkGetPhysicalDeviceQueueFamilyProperties(c.physical, &families, fam.data());
    int family = -1;
    for (uint32_t i = 0; i < families; i++)  // gráfica + computação (a apresentação vai precisar)
        if ((fam[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) { family = int(i); break; }
    if (family < 0) return Fail("fila de computação", VK_ERROR_FEATURE_NOT_PRESENT);
    c.family = uint32_t(family);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = c.family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkPhysicalDeviceFeatures features{};
    features.shaderInt64 = VK_TRUE;
    VkPhysicalDeviceFeatures has;
    vkGetPhysicalDeviceFeatures(c.physical, &has);
    const char* wantFill = std::getenv("SLY_GS_FILL");
    c.fill = has.dualSrcBlend && !g_exact && !(wantFill && wantFill[0] == '0');
    features.dualSrcBlend = c.fill;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.pEnabledFeatures = &features;
    vkEnumerateDeviceExtensionProperties(c.physical, nullptr, &extensionCount, nullptr);
    extensions.resize(extensionCount);
    vkEnumerateDeviceExtensionProperties(c.physical, nullptr, &extensionCount, extensions.data());
    const char* swapExtensions[2] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME};
    c.canPresent = c.canPresent && hasExtension(swapExtensions[0]);
    c.canShare = c.canPresent && c.canShare && hasExtension(swapExtensions[1]);
    if (c.canPresent) { dci.enabledExtensionCount = c.canShare ? 2 : 1; dci.ppEnabledExtensionNames = swapExtensions; }
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    const bool textures = c.wantTextures && TexturesSupported();
    if (c.wantTextures && !textures) std::fprintf(stderr, "[texturas] a placa não tem os recursos: ficam as originais\n");
    if (textures) {
        features.textureCompressionBC = features.samplerAnisotropy = VK_TRUE;
        f12.shaderSampledImageArrayNonUniformIndexing = f12.runtimeDescriptorArray = f12.descriptorBindingPartiallyBound = VK_TRUE;
        f12.descriptorBindingSampledImageUpdateAfterBind = f12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
        f12.descriptorIndexing = VK_TRUE;
        dci.pNext = &f12;
    }
    r = vkCreateDevice(c.physical, &dci, nullptr, &c.device);
    if (r != VK_SUCCESS) return Fail("vkCreateDevice", r);
#define LOAD_DEVICE(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(c.device, #name));
    VK_FUNCS_DEVICE(LOAD_DEVICE)
#undef LOAD_DEVICE
    vkGetDeviceQueue(c.device, c.family, 0, &c.queue);

    const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkBufferUsageFlags xfer = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!CreateScaled()) return false;
    if (!CreateBuffer(c.arena, 64u << 20, storage | xfer, false)) return false;
    for (auto& slot : c.slots)
        if (!CreateBuffer(slot.staging, 64u << 20, xfer, true)) return false;
    if (!CreateBuffer(c.cluts, 4096u * 256u * 4u, storage | xfer, false)) return false;
    if (!CreateBuffer(c.readback, 4u << 20, xfer, true)) return false;

    VkDescriptorSetLayoutBinding bindings[kBindings];
    for (uint32_t i = 0; i < kBindings; i++) {
        bindings[i] = VkDescriptorSetLayoutBinding{};
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo sli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sli.bindingCount = kBindings;
    sli.pBindings = bindings;
    vkCreateDescriptorSetLayout(c.device, &sli, nullptr, &c.setLayout);
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 64};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &c.setLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &range;
    vkCreatePipelineLayout(c.device, &pli, nullptr, &c.pipelineLayout);
    if (!CreatePipelines()) return false;

    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBindings};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 1;
    dpi.poolSizeCount = 1;
    dpi.pPoolSizes = &ps;
    vkCreateDescriptorPool(c.device, &dpi, nullptr, &c.pool);
    VkDescriptorSetAllocateInfo dsa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dsa.descriptorPool = c.pool;
    dsa.descriptorSetCount = 1;
    dsa.pSetLayouts = &c.setLayout;
    vkAllocateDescriptorSets(c.device, &dsa, &c.set);
    WriteDescriptors();

    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = c.family;
    vkCreateCommandPool(c.device, &cpi, nullptr, &c.commandPool);
    VkCommandBufferAllocateInfo cba{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cba.commandPool = c.commandPool;
    cba.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cba.commandBufferCount = 1;
    vkAllocateCommandBuffers(c.device, &cba, &c.commands);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(c.device, &fci, nullptr, &c.fence);
    for (auto& slot : c.slots) {
        vkAllocateCommandBuffers(c.device, &cba, &slot.commands);
        vkCreateFence(c.device, &fci, nullptr, &slot.fence);
        if (GpuTiming()) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = kTimeMarks;
            vkCreateQueryPool(c.device, &qi, nullptr, &slot.queries);
        }
    }
    for (auto& sh : c.shown) {
        vkAllocateCommandBuffers(c.device, &cba, &sh.commands);
        vkCreateFence(c.device, &fci, nullptr, &sh.fence);
    }

    c.textures = textures && InitTextures(cba, fci);
    if (c.fill && !InitFill()) {
        std::fprintf(stderr, "[vulkan] sem o circuito 3D: tudo em computação\n");
        c.fill = false;
    }

    // VRAM e vagas começam zeradas (como a VRAM da CPU).
    std::vector<uint32_t> zero(1u << 20, 0);
    GsVkWriteVram(zero.data());
    return true;
}

void Barrier(VkCommandBuffer cb)
{
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                       VK_ACCESS_TRANSFER_WRITE_BIT;
    // Com o circuito 3D entram os estágios dele: ele lê o arena, a VRAM e as paletas, e a volta para a VRAM lê as imagens.
    VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (c.fill) {
        stages |= VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                  VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        const VkAccessFlags write = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        mb.srcAccessMask |= write;
        mb.dstAccessMask |= write | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
    }
    vkCmdPipelineBarrier(cb, stages, stages, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

// Todo buffer de comandos começa com uma barreira: na mesma fila ela ordena contra os envios anteriores
// (que podem ainda estar rodando), então VRAM, arena e vagas são vistos na ordem em que foram enviados.
void BeginOn(VkCommandBuffer cb)
{
    vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &bi);
    Barrier(cb);
}

void SubmitOn(VkCommandBuffer cb, VkFence fence)
{
    vkEndCommandBuffer(cb);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    vkResetFences(c.device, 1, &fence);
    std::lock_guard<std::mutex> lock(c.queueLock);
    const VkResult r = vkQueueSubmit(c.queue, 1, &si, fence);
    if (r != VK_SUCCESS) Fail("vkQueueSubmit", r);
}

void Begin() { BeginOn(c.commands); }

void SubmitAndWait()
{
    SubmitOn(c.commands, c.fence);
    WaitFence(&c.fence);
}

}  // namespace

bool GsVkInit(bool exact, bool textures)
{
    if (c.ready) return true;
    c.wantTextures = textures;
    g_exact = exact;
    c.ready = InitInner();
    if (c.ready) std::fprintf(stderr, "[vulkan] GS na GPU: %s, resolução interna %ux%u\n", c.name, g_scaleX, g_scaleY);
    return c.ready;
}

bool GsVkReady() { return c.ready; }
bool GsVkRequestScale(int x, int y)
{
    if (x < 1 || y < 1 || x > 5 || y > 5 || x * y > kMaxPlanes) return false;
    g_wanted = uint32_t(x) | uint32_t(y) << 8;
    return true;
}

void GsVkWantedScale(int* x, int* y)
{
    const uint32_t w = g_wanted;
    *x = int(w & 0xFF);
    *y = int(w >> 8);
}

bool GsVkApplyScale()
{
    static uint32_t applied = 0;
    if (!c.ready) return false;
    const uint32_t wanted = g_wanted;
    if (!applied) applied = wanted;  // GsVkInit já usou o primeiro pedido
    if (wanted == applied) return false;
    applied = wanted;
    const uint32_t oldX = g_scaleX, oldY = g_scaleY;
    static std::vector<uint32_t> vram(1u << 20);
    GsVkReadVram(vram.data());
    std::lock_guard<std::mutex> lock(c.shownLock);  // a janela não pega quadros durante a troca
    WaitIdle();
    for (auto& slot : c.slots) slot.busy = false;
    for (auto& sh : c.shown) sh.inFlight = false;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(c.physical, &props);
    ChooseScale(props.limits.maxStorageBufferRange);
    DestroyScaled();
    if (!CreateScaled() || !CreatePipelines()) {
        std::fprintf(stderr, "[vulkan] sem recursos para %ux%u: volta a %ux%u\n", g_scaleX, g_scaleY, oldX, oldY);
        DestroyScaled();
        g_scaleX = oldX;
        g_scaleY = oldY;
        applied = oldX | oldY << 8;
        g_wanted = applied;
        if (!CreateScaled() || !CreatePipelines()) {
            std::fprintf(stderr, "[vulkan] não foi possível recriar a imagem\n");
            PortExit(6);
        }
    }
    WriteDescriptors();
    GsVkWriteVram(vram.data());
    std::fprintf(stderr, "[vulkan] resolução interna agora %ux%u\n", g_scaleX, g_scaleY);
    return true;
}

uint32_t GsVkScaleX() { return g_scaleX; }
uint32_t GsVkScaleY() { return g_scaleY; }
const char* GsVkDeviceName() { return c.name; }

void GsVkWriteVram(const uint32_t* vram)
{
    std::memcpy(c.readback.mapped, vram, 4u << 20);
    Begin();
    std::vector<VkBufferCopy> copies;  // a mesma VRAM em todos os planos
    for (uint32_t p = 0; p < Planes(); p++) copies.push_back({0, p * kPlaneBytes, kPlaneBytes});
    vkCmdCopyBuffer(c.commands, c.readback.buffer, c.vram.buffer, uint32_t(copies.size()), copies.data());
    Barrier(c.commands);
    SubmitAndWait();
}

void GsVkWriteClut(uint32_t slot, const uint32_t* colors)
{
    std::memcpy(c.readback.mapped, colors, 1024);
    Begin();
    VkBufferCopy copy{0, VkDeviceSize(slot) * 1024, 1024};
    vkCmdCopyBuffer(c.commands, c.readback.buffer, c.cluts.buffer, 1, &copy);
    Barrier(c.commands);
    SubmitAndWait();
}

void GsVkSubmit(const uint8_t* arena, size_t arenaBytes, const GsVkDispatch* d, size_t count)
{
    if (!c.ready || !count) return;
    Context::Slot& slot = c.slots[c.nextSlot];
    c.nextSlot = (c.nextSlot + 1) % Context::kSlots;
    if (slot.busy) {  // o staging deste envio ainda pode estar sendo lido pela GPU
        WaitFence(&slot.fence);
        slot.busy = false;
    }
    if (slot.queries) CollectTimes(slot);
    if (arenaBytes > c.arena.size || arenaBytes > slot.staging.size) {  // cresce (raro: listas muito grandes)
        WaitIdle();
        for (auto& sl : c.slots) sl.busy = false;
        const VkDeviceSize size = (arenaBytes + (16u << 20)) & ~size_t(0xFFFFF);
        const VkBufferUsageFlags xfer = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (arenaBytes > c.arena.size) {
            DestroyBuffer(c.arena);
            CreateBuffer(c.arena, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | xfer, false);
            WriteDescriptors();
        }
        if (arenaBytes > slot.staging.size) {
            DestroyBuffer(slot.staging);
            CreateBuffer(slot.staging, size, xfer, true);
        }
    }
    std::memcpy(slot.staging.mapped, arena, arenaBytes);
    VkCommandBuffer cb = slot.commands;
    BeginOn(cb);
    auto mark = [&](uint32_t kind) {
        if (!slot.queries || slot.marks.size() + 1 >= kTimeMarks) return;
        slot.marks.push_back(uint8_t(kind));
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, slot.queries, uint32_t(slot.marks.size()));
    };
    if (slot.queries) {
        vkCmdResetQueryPool(cb, slot.queries, 0, kTimeMarks);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, slot.queries, 0);
    }
    if (arenaBytes) {  // os shaders leem o arena muitas vezes: melhor da memória da GPU que pelo PCIe
        VkBufferCopy copy{0, 0, (arenaBytes + 3) & ~size_t(3)};
        vkCmdCopyBuffer(cb, slot.staging.buffer, c.arena.buffer, 1, &copy);
        Barrier(cb);
        mark(kTimeArena);
    }
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipelineLayout, 0, 1, &c.set, 0, nullptr);
    uint32_t bound = ~0u;
    VkPipelineLayout boundLayout = VK_NULL_HANDLE;
    FillRecorder fill{cb};
    for (size_t i = 0; i < count; i++) {
        if (d[i].pipeline == kGsVkFillPass) { if (!fill.inside || fill.color != d[i].push[0] || fill.depth != d[i].push[1]) fill.Begin(d[i].push[0], d[i].push[1]); continue; }
        if (d[i].pipeline == kGsVkImport) { fill.Import(d[i].push); continue; }
        if (d[i].pipeline == kGsVkFill) { fill.Fill(d[i].push); continue; }
        if (fill.End()) { Barrier(cb); mark(kTimeFill); }
        if (d[i].pipeline == kGsVkExport) {
            const uint32_t* p = d[i].push;
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.exportPipeline);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.exportLayout, 0, 1, &c.set, 0, nullptr);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.exportLayout, 1, 1, &c.surfaces[p[0]].sampled, 0, nullptr);
            const uint32_t k[8] = {p[2], p[3], p[1], p[4], p[5]};
            vkCmdPushConstants(cb, c.exportLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 32, k);
            vkCmdDispatch(cb, p[6], p[7], Planes());
            Barrier(cb);
            mark(kTimeExport);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipelineLayout, 0, 1, &c.set, 0, nullptr);
            bound = ~0u;
            boundLayout = VK_NULL_HANDLE;
            continue;
        }
        if (d[i].pipeline == kGsVkSnapshot) {  // trecho da VRAM para o rascunho (textura com feedback)
            VkBufferCopy copies[kMaxPlanes];
            for (uint32_t p = 0; p < Planes(); p++) {
                const VkDeviceSize at = p * kPlaneBytes + VkDeviceSize(d[i].push[0]) * 4;
                copies[p] = {at, at, VkDeviceSize(d[i].push[1]) * 4};
            }
            vkCmdCopyBuffer(cb, c.vram.buffer, c.scratch.buffer, Planes(), copies);
            Barrier(cb);
            mark(kTimeSnapshot);
            continue;
        }
        if (d[i].pipeline != bound) {
            bound = d[i].pipeline;
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipelines[bound]);
        }
        const VkPipelineLayout layout = c.textures && (d[i].pipeline == kGsVkDraw || d[i].pipeline == kGsVkDrawScreen) ? c.texturePipelineLayout : c.pipelineLayout;
        if (layout != boundLayout) {
            // O intervalo de constantes e o conjunto 0 são iguais nos dois: o conjunto 0 segue valendo.
            boundLayout = layout;
            if (layout == c.texturePipelineLayout) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 1, 1, &c.textureSet, 0, nullptr);
        }
        vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 64, d[i].push);
        if (d[i].groupsX && d[i].groupsY) vkCmdDispatch(cb, d[i].groupsX, d[i].groupsY, d[i].pipeline == kGsVkClut ? 1 : Planes());
        Barrier(cb);
        mark(d[i].pipeline);
    }
    if (fill.End()) { Barrier(cb); mark(kTimeFill); }
    SubmitOn(cb, slot.fence);
    slot.busy = true;
}

bool GsVkFillReady() { return c.ready && c.fill && Planes() > 1; }
uint32_t GsVkSurfaceEpoch() { return c.surfaceEpoch; }

int GsVkSurface(bool depth, uint32_t bw, uint32_t bp)
{
    Context::Surface* free = nullptr;
    for (auto& s : c.surfaces) {
        if (s.image && s.depth == depth && s.bw == bw && s.bp == bp) return int(&s - c.surfaces.data());
        if (!s.image && !free) free = &s;
    }
    if (!free) return -1;
    Context::Surface& s = *free;
    s.depth = depth;
    s.bw = bw;
    s.bp = bp;
    s.fresh = true;
    const VkExtent2D size = SurfaceSize(s);
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = depth ? c.depthFormat : VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent = {size.width, size.height, 1};
    ii.mipLevels = ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT);
    if (vkCreateImage(c.device, &ii, nullptr, &s.image) != VK_SUCCESS) { s.image = VK_NULL_HANDLE; return -1; }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(c.device, s.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    const int type = FindMemory(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    ai.memoryTypeIndex = uint32_t(type);
    if (type < 0 || vkAllocateMemory(c.device, &ai, nullptr, &s.memory) != VK_SUCCESS) {
        vkDestroyImage(c.device, s.image, nullptr);
        s.image = VK_NULL_HANDLE;
        s.memory = VK_NULL_HANDLE;
        return -1;
    }
    vkBindImageMemory(c.device, s.image, s.memory, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = s.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ii.format;
    vi.subresourceRange = {VkImageAspectFlags(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1};
    vkCreateImageView(c.device, &vi, nullptr, &s.view);
    const VkDescriptorImageInfo info{VK_NULL_HANDLE, s.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr[2] = {};
    for (int i = 0; i < 2; i++) {
        wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wr[i].dstSet = i ? s.frame : s.sampled;
        wr[i].descriptorCount = 1;
        wr[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        wr[i].pImageInfo = &info;
    }
    vkUpdateDescriptorSets(c.device, depth ? 1 : 2, wr, 0, nullptr);
    return int(&s - c.surfaces.data());
}

bool GsVkTexturesReady() { return c.textures; }
uint64_t GsVkTextureBudget() { return std::min<uint64_t>(c.heapBytes / 2, 4ull << 30); }

uint64_t GsVkTextureCreate(uint32_t index, const GsVkImage& im)
{
    if (!c.textures || index >= c.images.size() || im.bytes > kTextureStaging) return 0;
    Context::Upload* up = nullptr;
    for (auto& u : c.uploads) {
        if (u.busy && vkGetFenceStatus(c.device, u.fence) == VK_SUCCESS) u.busy = false;
        if (!u.busy) { up = &u; break; }
    }
    if (!up) return 0;
    Context::Image out;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = im.rgba ? VK_FORMAT_R8G8B8A8_UNORM : im.bc1 ? VK_FORMAT_BC1_RGBA_UNORM_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
    ii.extent = {im.w, im.h, 1};
    ii.mipLevels = im.levels;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (vkCreateImage(c.device, &ii, nullptr, &out.image) != VK_SUCCESS) return 0;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(c.device, out.image, &req);
    out.size = (req.size + 0xFFFF) & ~VkDeviceSize(0xFFFF);  // múltiplos de 64 KB: servem a qualquer alinhamento pedido
    auto& pieces = c.freePieces[out.size];
    if (!pieces.empty()) {
        out.piece = pieces.back();
        pieces.pop_back();
    } else {
        if (!c.block.memory || c.block.offset + out.size > kTextureBlock) {
            const int type = FindMemory(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            ai.allocationSize = std::max(kTextureBlock, out.size);
            ai.memoryTypeIndex = uint32_t(type);
            VkDeviceMemory memory = VK_NULL_HANDLE;
            if (type < 0 || vkAllocateMemory(c.device, &ai, nullptr, &memory) != VK_SUCCESS) {
                vkDestroyImage(c.device, out.image, nullptr);
                return 0;
            }
            c.block = {memory, 0};
        }
        out.piece = c.block;
        c.block.offset += out.size;
    }
    vkBindImageMemory(c.device, out.image, out.piece.memory, out.piece.offset);
    std::memcpy(up->staging.mapped, im.data, im.bytes);
    VkCommandBuffer cb = up->commands;
    BeginOn(cb);
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = out.image;
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, im.levels, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    std::vector<VkBufferImageCopy> regions;
    VkDeviceSize at = 0;
    for (uint32_t l = 0; l < im.levels; l++) {
        const uint32_t w = std::max(im.w >> l, 1u), h = std::max(im.h >> l, 1u);
        VkBufferImageCopy rg{};
        rg.bufferOffset = at;
        rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
        rg.imageExtent = {w, h, 1};
        regions.push_back(rg);
        at += im.rgba ? VkDeviceSize(w) * h * 4 : VkDeviceSize((w + 3) / 4) * ((h + 3) / 4) * (im.bc1 ? 8 : 16);
    }
    vkCmdCopyBufferToImage(cb, up->staging.buffer, out.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, uint32_t(regions.size()), regions.data());
    ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    SubmitOn(cb, up->fence);
    up->busy = true;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = out.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ii.format;
    vi.subresourceRange = ib.subresourceRange;
    vkCreateImageView(c.device, &vi, nullptr, &out.view);
    const VkDescriptorImageInfo info{VK_NULL_HANDLE, out.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = c.textureSet;
    wr.dstBinding = 1;
    wr.dstArrayElement = index;
    wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    wr.pImageInfo = &info;
    vkUpdateDescriptorSets(c.device, 1, &wr, 0, nullptr);
    c.images[index] = out;
    return out.size;
}

void GsVkTextureDestroy(uint32_t index)
{
    if (index >= c.images.size() || !c.images[index].image) return;
    Context::Image& im = c.images[index];
    vkDestroyImageView(c.device, im.view, nullptr);
    vkDestroyImage(c.device, im.image, nullptr);
    c.freePieces[im.size].push_back(im.piece);
    im = Context::Image{};
}

void GsVkReadVram(uint32_t* out) { GsVkReadVramRange(out, 0, 1u << 20); }

void GsVkReadVramRange(uint32_t* out, uint32_t firstWord, uint32_t words)
{
    if (!c.ready || !words) return;
    firstWord = std::min<uint32_t>(firstWord, 1u << 20);
    words = std::min<uint32_t>(words, (1u << 20) - firstWord);
    Begin();
    VkBufferCopy copy{VkDeviceSize(firstWord) * 4, VkDeviceSize(firstWord) * 4, VkDeviceSize(words) * 4};
    vkCmdCopyBuffer(c.commands, c.vram.buffer, c.readback.buffer, 1, &copy);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(c.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    SubmitAndWait();  // a fila executa em ordem: espera também os envios anteriores
    std::memcpy(out + firstWord, static_cast<const uint32_t*>(c.readback.mapped) + firstWord, size_t(words) * 4);
}

void GsVkRun(const uint8_t* arena, size_t arenaBytes, const GsVkDispatch* d, size_t count, uint32_t* vramOut)
{
    GsVkSubmit(arena, arenaBytes, d, count);
    if (vramOut) GsVkReadVram(vramOut);
}

namespace {

void ImageLayout(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst)
{
    VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ib.srcAccessMask = src;
    ib.dstAccessMask = dst;
    ib.oldLayout = from;
    ib.newLayout = to;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = image;
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
}

// A imagem do quadro na vaga, do tamanho pedido (com shownLock).
bool ShownImage(Context::Shown& sh, uint32_t w, uint32_t h)
{
    if (sh.image && sh.imageW == w && sh.imageH == h) return true;
    if (sh.image) { WaitIdle(); DestroyShownImage(sh); }  // a janela pode estar lendo a antiga
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent = {w, h, 1};
    ii.mipLevels = ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkResult r = vkCreateImage(c.device, &ii, nullptr, &sh.image);
    if (r != VK_SUCCESS) { sh.image = VK_NULL_HANDLE; return Fail("imagem do quadro", r); }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(c.device, sh.image, &req);
    const int type = FindMemory(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = uint32_t(type);
    r = type < 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vkAllocateMemory(c.device, &ai, nullptr, &sh.memory);
    if (r != VK_SUCCESS) { sh.memory = VK_NULL_HANDLE; DestroyShownImage(sh); return Fail("memória do quadro", r); }
    vkBindImageMemory(c.device, sh.image, sh.memory, 0);
    sh.imageW = w;
    sh.imageH = h;
    return true;
}

}  // namespace

std::atomic<bool> g_smooth{true};
void GsVkSetSmooth(bool on) { g_smooth = on; }
bool GsVkSmooth() { return g_smooth; }

// --- Acabamento, avisos e fotos (com shownLock) ---------------------------------------------------------------
// O filtro CRT desenha as linhas já no tamanho em que a imagem aparece: esticadas depois, elas ondulariam.
static void CrtSize(float aspect, uint32_t* w, uint32_t* h)
{
    uint32_t pw = c.pictureW, ph = c.pictureH;
    if (!pw || !ph) { ph = 1080; pw = uint32_t(1080 * aspect + 0.5f); }
    while (VkDeviceSize(pw) * ph * 4 > kFinishBytes) { pw = (pw + 1) / 2; ph = (ph + 1) / 2; }  // 4K: metade exata
    *w = pw;
    *h = ph;
}

static VkDeviceSize Finish(VkCommandBuffer cb, const PortFinish& f, VkDeviceSize from, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH)
{
    const VkDeviceSize to = DisplayBytes();
    uint32_t push[16] = {w, h, uint32_t(from / 4), outW, outH, uint32_t(to / 4)};
    const float values[5] = {f.sharpness, f.brightness, f.contrast, f.saturation, f.crt};
    std::memcpy(push + 6, values, sizeof values);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.finishPipeline);
    vkCmdPushConstants(cb, c.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 64, push);
    vkCmdDispatch(cb, (outW + 15) / 16, (outH + 15) / 16, 1);
    Barrier(cb);
    return to;
}

static int PrepareLayers(Context::Shown& sh, float aspect, PortOverlayLayer layers[2])
{
    const int n = PortOverlayLayers(aspect, layers);
    for (int i = 0; i < n; i++) {
        if (sh.overlayOf[i] == layers[i].image) continue;
        if (!sh.overlay[i].buffer && !CreateBuffer(sh.overlay[i], kOverlayBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) return i;
        std::memcpy(sh.overlay[i].mapped, layers[i].image->rgba.data(), layers[i].image->rgba.size() * 4);
        sh.overlayOf[i] = layers[i].image;
    }
    return n;
}

static void DrawLayer(VkCommandBuffer cb, Context::Shown& sh, int i, const PortOverlayLayer& l, float aspect, VkDeviceSize frame, uint32_t w, uint32_t h)
{
    const PortOverlayImage& im = *l.image;
    const VkDeviceSize at = DisplayBytes() + kFinishBytes + VkDeviceSize(i) * kOverlayBytes;
    const VkBufferCopy copy{0, at, im.rgba.size() * 4};
    vkCmdCopyBuffer(cb, sh.overlay[i].buffer, c.display.buffer, 1, &copy);
    Barrier(cb);
    const float sy = float(h) / float(kPortOverlayHeight), sx = float(w) / (float(kPortOverlayHeight) * aspect);
    const float rect[4] = {l.x * sx, l.y * sy, (l.x + float(im.w)) * sx, (l.y + float(im.h)) * sy};
    const int left = int(std::floor(rect[0])), top = int(std::floor(rect[1]));
    const uint32_t across = uint32_t(int(std::ceil(rect[2])) - left), down = uint32_t(int(std::ceil(rect[3])) - top);
    uint32_t push[16] = {w, h, uint32_t(frame / 4), uint32_t(left), uint32_t(top)};
    std::memcpy(push + 5, rect, sizeof rect);
    push[9] = uint32_t(im.w);
    push[10] = uint32_t(im.h);
    push[11] = uint32_t(at / 4);
    std::memcpy(push + 12, &l.alpha, 4);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.overlayPipeline);
    vkCmdPushConstants(cb, c.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 64, push);
    vkCmdDispatch(cb, (across + 15) / 16, (down + 15) / 16, 1);
    Barrier(cb);
}

static void TakePhoto(VkCommandBuffer cb, Context::Shown* sh, VkDeviceSize from, uint32_t w, uint32_t h)
{
    if (c.photoOf || !PortPhotoWanted()) return;
    if (!c.photo.buffer && !CreateBuffer(c.photo, HostBytes(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true)) return;
    const VkBufferCopy copy{from, 0, VkDeviceSize(w) * h * 4};
    vkCmdCopyBuffer(cb, c.display.buffer, c.photo.buffer, 1, &copy);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    Barrier(cb);  // os avisos escrevem sobre o que acabou de ser copiado
    c.photoOf = sh;
    c.photoSeq = c.shownSeq + 1;  // o número que este quadro vai receber
    c.photoW = w;
    c.photoH = h;
}

// A foto de um quadro anterior já chegou à memória?
static void CollectPhoto()
{
    if (!c.photoOf || c.photoOf->seq < c.photoSeq) return;
    if (c.photoOf->seq == c.photoSeq && vkGetFenceStatus(c.device, c.photoOf->fence) != VK_SUCCESS) return;
    const uint32_t* p = static_cast<const uint32_t*>(c.photo.mapped);
    PortPhotoSave(std::vector<uint32_t>(p, p + size_t(c.photoW) * c.photoH), c.photoW, c.photoH, 4.0f / 3.0f * g_portWideScale);
    c.photoOf = nullptr;
}

// Compõe um quadro de w x h (em pixels da saída) numa vaga e o envia. `draw` grava os comandos, depois do BeginOn, e devolve onde o
// quadro ficou no buffer de exibição, em bytes; `prepare` roda antes, com a vaga já livre.
template <class Prepare, class Draw>
static bool SubmitShown(uint32_t w, uint32_t h, Prepare prepare, Draw draw)
{
    std::lock_guard<std::mutex> lock(c.shownLock);
    CollectPhoto();
    const float aspect = 4.0f / 3.0f * g_portWideScale;
    const uint32_t drawnW = w, drawnH = h;
    const PortFinish finish = PortVideoFinish();
    if (finish.crt != 0) CrtSize(aspect, &w, &h);  // daqui em diante, w e h são os do quadro mostrado
    const bool finished = finish.Any() && VkDeviceSize(w) * h * 4 <= kFinishBytes;
    if (!finished) { w = drawnW; h = drawnH; }
    const bool present = c.presenting;
    // Vaga livre (a de envio mais antigo); se as três estão em voo (a janela não pegou nenhuma), a mais antiga é reaproveitada.
    Context::Shown* sh = nullptr;
    for (auto& s : c.shown)
        if (!s.inFlight && (!sh || s.seq < sh->seq)) sh = &s;
    if (!sh) {
        for (auto& s : c.shown)
            if (!sh || s.seq < sh->seq) sh = &s;
        sh->inFlight = false;
    }
    if (sh->sent) WaitFence(&sh->fence);
    sh->sent = false;
    if (present) DestroyBuffer(sh->host);
    else if (!sh->host.buffer && !CreateBuffer(sh->host, HostBytes(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true)) return false;
    if (present && !ShownImage(*sh, w, h)) return false;
    VkCommandBuffer cb = sh->commands;
    const VkDeviceSize frameBytes = VkDeviceSize(w) * h * 4;
    if (!prepare(*sh)) return false;
    PortOverlayLayer layers[2];
    const int layerCount = PrepareLayers(*sh, aspect, layers);
    BeginOn(cb);  // a barreira ordena contra os desenhos já enviados (mesma fila)
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipelineLayout, 0, 1, &c.set, 0, nullptr);
    VkDeviceSize from = draw(cb, *sh, VkDeviceSize(drawnW) * drawnH * 4);
    if (finished) from = Finish(cb, finish, from, drawnW, drawnH, w, h);
    TakePhoto(cb, sh, from, w, h);
    for (int i = 0; i < layerCount; i++) DrawLayer(cb, *sh, i, layers[i], aspect, from, w, h);
    if (present) {
        ImageLayout(cb, sh->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy rg{};
        rg.bufferOffset = from;
        rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        rg.imageExtent = {w, h, 1};
        vkCmdCopyBufferToImage(cb, c.display.buffer, sh->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
        ImageLayout(cb, sh->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    } else {
        VkBufferCopy copy{from, 0, frameBytes};
        vkCmdCopyBuffer(cb, c.display.buffer, sh->host.buffer, 1, &copy);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    SubmitOn(cb, sh->fence);
    sh->sent = true;
    sh->inFlight = true;
    sh->seq = ++c.shownSeq;
    sh->w = w;
    sh->h = h;
    return true;
}

// As três últimas palavras dos dois shaders que escrevem o quadro (gs_show.glsl).
static void PutShow(uint32_t push[16])
{
    const float power = PortVideoPower(), aspect = 4.0f / 3.0f * g_portWideScale;
    std::memcpy(push + 13, &power, 4);
    push[14] = uint32_t(PortVideoFps());
    std::memcpy(push + 15, &aspect, 4);
}

void GsVkDisplaySubmit(const uint32_t circuits[16], uint32_t w, uint32_t h)
{
    uint32_t push[16];
    std::copy_n(circuits, 16, push);
    PutShow(push);
    if (!c.ready || !w || !h || uint64_t(w) * h * 4 > kPlaneBytes) return;
    w *= g_scaleX;
    h *= g_scaleY;
    SubmitShown(w, h, [](Context::Shown&) { return true; }, [&](VkCommandBuffer cb, Context::Shown&, VkDeviceSize frameBytes) -> VkDeviceSize {
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.displayPipeline);
        vkCmdPushConstants(cb, c.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 64, push);
        vkCmdDispatch(cb, (w + 15) / 16, (h + 15) / 16, 1);
        Barrier(cb);
        // Bordas lisas (gs_smooth.comp): lê o quadro no começo do buffer e escreve o suavizado logo depois dele. Em 1x1 a imagem é a do PS2.
        if (g_smooth && Planes() > 1 && frameBytes * 2 <= DisplayBytes()) {
            const uint32_t size[16] = {w, h};
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.smoothPipeline);
            vkCmdPushConstants(cb, c.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 64, size);
            vkCmdDispatch(cb, (w + 15) / 16, (h + 15) / 16, 1);
            Barrier(cb);
            return frameBytes;
        }
        return 0;
    });
}

bool GsVkMovieSubmit(const uint8_t* nv12, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH, float x0, float y0, float step)
{
    const VkDeviceSize bytes = VkDeviceSize(w) * h * 3 / 2, at = VkDeviceSize(outW) * outH * 4;
    if (!c.ready || at + bytes > DisplayBytes()) return false;
    return SubmitShown(outW, outH, [&](Context::Shown& sh) {
        if (sh.movie.size != bytes) {
            DestroyBuffer(sh.movie);
            if (!CreateBuffer(sh.movie, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true)) return false;
        }
        std::memcpy(sh.movie.mapped, nv12, size_t(bytes));
        return true;
    }, [&](VkCommandBuffer cb, Context::Shown& sh, VkDeviceSize) -> VkDeviceSize {
        const VkBufferCopy copy{0, at, bytes};
        vkCmdCopyBuffer(cb, sh.movie.buffer, c.display.buffer, 1, &copy);
        Barrier(cb);
        uint32_t push[16] = {outW, outH, w, h, uint32_t(at / 4), uint32_t((at + VkDeviceSize(w) * h) / 4)};
        const float view[3] = {x0, y0, step};
        std::memcpy(push + 6, view, sizeof view);
        PutShow(push);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.moviePipeline);
        vkCmdPushConstants(cb, c.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 64, push);
        vkCmdDispatch(cb, (outW + 15) / 16, (outH + 15) / 16, 1);
        Barrier(cb);
        return 0;
    });
}

bool GsVkDisplayFetch(uint32_t* rgba, uint32_t maxPixels, uint32_t* w, uint32_t* h, bool wait)
{
    if (!c.ready || c.presenting) return false;
    std::lock_guard<std::mutex> lock(c.shownLock);
    Context::Shown* best = nullptr;
    for (auto& s : c.shown) {
        if (!s.inFlight || !s.host.buffer || s.seq <= c.fetchedSeq) continue;
        if (wait) vkWaitForFences(c.device, 1, &s.fence, VK_TRUE, UINT64_MAX);
        else if (vkGetFenceStatus(c.device, s.fence) != VK_SUCCESS) continue;
        if (!best || s.seq > best->seq) best = &s;
    }
    if (!best) return false;
    // Pronto: os mais antigos que ele não serão mais mostrados.
    for (auto& s : c.shown)
        if (s.inFlight && s.seq <= best->seq) s.inFlight = false;
    c.fetchedSeq = best->seq;
    if (uint64_t(best->w) * best->h > maxPixels) return false;
    std::memcpy(rgba, best->host.mapped, size_t(best->w) * best->h * 4);
    *w = best->w;
    *h = best->h;
    return true;
}

namespace {

void DestroySwap()
{
    Context::Swap& s = c.swap;
    WaitIdle();
    for (VkSemaphore& d : s.drawn) vkDestroySemaphore(c.device, d, nullptr);
    s.drawn.clear();
    s.images.clear();
    if (s.chain) vkDestroySwapchainKHR(c.device, s.chain, nullptr);
    s.chain = VK_NULL_HANDLE;
}

// (Re)cria as imagens da janela no tamanho atual dela. Minimizada (tamanho zero): sem imagens e sem erro.
VkResult CreateSwap()
{
    Context::Swap& s = c.swap;
    VkSurfaceCapabilitiesKHR caps;
    VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical, s.surface, &caps);
    if (r != VK_SUCCESS) return r;
    DestroySwap();
    s.size = caps.currentExtent;
    if (!s.size.width || !s.size.height) return VK_SUCCESS;
    VkSwapchainCreateInfoKHR si{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    si.surface = s.surface;
    si.minImageCount = std::max(caps.minImageCount, 3u);
    if (caps.maxImageCount) si.minImageCount = std::min(si.minImageCount, caps.maxImageCount);
    si.imageFormat = s.format;
    si.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    si.imageExtent = s.size;
    si.imageArrayLayers = 1;
    si.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    si.preTransform = caps.currentTransform;
    si.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    si.presentMode = s.mode;
    si.clipped = VK_TRUE;
    // Sem isto o driver toma a tela cheia só para o jogo: as capturas de tela saem pretas e trocar de janela pisca.
    VkSurfaceFullScreenExclusiveInfoEXT share{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT};
    share.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_DISALLOWED_EXT;
    if (c.canShare) si.pNext = &share;
    r = vkCreateSwapchainKHR(c.device, &si, nullptr, &s.chain);
    if (r != VK_SUCCESS) { s.chain = VK_NULL_HANDLE; return r; }
    uint32_t n = 0;
    vkGetSwapchainImagesKHR(c.device, s.chain, &n, nullptr);
    s.images.resize(n);
    vkGetSwapchainImagesKHR(c.device, s.chain, &n, s.images.data());
    const VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    s.drawn.resize(n);
    for (VkSemaphore& d : s.drawn) vkCreateSemaphore(c.device, &sci, nullptr, &d);
    // Os de aquisição podem ter ficado sinalizados sem uso.
    for (auto& f : s.frames) {
        if (f.acquired) vkDestroySemaphore(c.device, f.acquired, nullptr);
        vkCreateSemaphore(c.device, &sci, nullptr, &f.acquired);
    }
    return VK_SUCCESS;
}

int ClosePresent(const char* what, VkResult r)
{
    Fail(what, r);
    c.presenting = false;
    DestroySwap();
    vkDestroySurfaceKHR(c.instance, c.swap.surface, nullptr);
    c.swap.surface = VK_NULL_HANDLE;
    return -1;
}

}  // namespace

bool GsVkPresentOpen(void* hwnd)
{
    if (!c.ready || !c.canPresent || !hwnd) return false;
    Context::Swap& s = c.swap;
    VkWin32SurfaceCreateInfoKHR wi{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    wi.hinstance = GetModuleHandleA(nullptr);
    wi.hwnd = static_cast<HWND>(hwnd);
    VkResult r = vkCreateWin32SurfaceKHR(c.instance, &wi, nullptr, &s.surface);
    if (r != VK_SUCCESS) return Fail("vkCreateWin32SurfaceKHR", r);
    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(c.physical, c.family, s.surface, &supported);
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical, s.surface, &caps);
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(c.physical, s.surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(c.physical, s.surface, &n, formats.data());
    for (const auto& f : formats)  // sem conversão sRGB: os valores do quadro já são os da tela
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { s.format = f.format; break; }
    VkFormatProperties fp{};
    vkGetPhysicalDeviceFormatProperties(c.physical, s.format, &fp);
    if (!supported || !s.format || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
        vkDestroySurfaceKHR(c.instance, s.surface, nullptr);
        s.surface = VK_NULL_HANDLE;
        return false;
    }
    // MAILBOX: imagem inteira, sem segurar a fila que o GS também usa; só há uma apresentação por quadro do jogo. Senão, VSync comum.
    vkGetPhysicalDeviceSurfacePresentModesKHR(c.physical, s.surface, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(c.physical, s.surface, &n, modes.data());
    if (std::count(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR)) s.mode = VK_PRESENT_MODE_MAILBOX_KHR;
    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = c.family;
    vkCreateCommandPool(c.device, &cpi, nullptr, &s.pool);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (auto& f : s.frames) {
        VkCommandBufferAllocateInfo cba{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cba.commandPool = s.pool;
        cba.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cba.commandBufferCount = 1;
        vkAllocateCommandBuffers(c.device, &cba, &f.commands);
        vkCreateFence(c.device, &fci, nullptr, &f.fence);
    }
    r = CreateSwap();
    if (r != VK_SUCCESS) { ClosePresent("vkCreateSwapchainKHR", r); return false; }
    c.presenting = true;
    return true;
}

int GsVkPresent(float aspect, bool redraw)
{
    Context::Swap& s = c.swap;
    auto newest = [] {  // com shownLock
        Context::Shown* best = nullptr;
        for (auto& sh : c.shown)
            if (sh.sent && sh.image && (!best || sh.seq > best->seq)) best = &sh;
        return best;
    };
    {
        std::lock_guard<std::mutex> lock(c.shownLock);
        const Context::Shown* sh = newest();
        if (!sh || (sh->seq <= c.fetchedSeq && !redraw)) return 0;
    }
    if (redraw || !s.chain) {  // o tamanho da janela pode ter mudado
        VkSurfaceCapabilitiesKHR caps;
        VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c.physical, s.surface, &caps);
        if (r == VK_SUCCESS && (!s.chain || caps.currentExtent.width != s.size.width || caps.currentExtent.height != s.size.height) &&
            (caps.currentExtent.width || s.chain)) r = CreateSwap();
        if (r != VK_SUCCESS) return ClosePresent("troca do tamanho da janela", r);
        if (!s.chain) return 0;  // minimizada
    }
    Context::Swap::Frame& f = s.frames[s.next];
    vkWaitForFences(c.device, 1, &f.fence, VK_TRUE, UINT64_MAX);
    uint32_t index = 0;
    VkResult r = vkAcquireNextImageKHR(c.device, s.chain, 100000000, f.acquired, VK_NULL_HANDLE, &index);
    if (r == VK_TIMEOUT || r == VK_NOT_READY) return 0;
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        r = CreateSwap();
        return r == VK_SUCCESS ? 0 : ClosePresent("vkCreateSwapchainKHR", r);
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return ClosePresent("vkAcquireNextImageKHR", r);
    s.next = (s.next + 1) % 2;
    const VkImage target = s.images[index];
    {
        // Não espera o quadro ficar pronto: na mesma fila, a leitura abaixo já vem depois da escrita dele.
        std::lock_guard<std::mutex> lock(c.shownLock);
        const Context::Shown* sh = newest();
        VkCommandBuffer cb = f.commands;
        vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cb, &bi);
        ImageLayout(cb, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        const VkClearColorValue black{{0, 0, 0, 1}};
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
        if (sh) {  // nulo só se a resolução interna mudou neste instante
            ImageLayout(cb, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            const float ww = float(s.size.width), wh = float(s.size.height);
            const float dw = std::min(ww, wh * aspect), dh = std::min(wh, ww / aspect);
            c.pictureW = uint32_t(dw + 0.5f);
            c.pictureH = uint32_t(dh + 0.5f);
            const int32_t x0 = int32_t((ww - dw) / 2 + 0.5f), y0 = int32_t((wh - dh) / 2 + 0.5f);
            const int32_t x1 = std::clamp(int32_t(float(x0) + dw + 0.5f), x0 + 1, int32_t(s.size.width));
            const int32_t y1 = std::clamp(int32_t(float(y0) + dh + 0.5f), y0 + 1, int32_t(s.size.height));
            VkImageBlit b{};
            b.srcSubresource = b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            b.srcOffsets[1] = {int32_t(sh->imageW), int32_t(sh->imageH), 1};
            b.dstOffsets[0] = {x0, y0, 0};
            b.dstOffsets[1] = {x1, y1, 1};
            vkCmdBlitImage(cb, sh->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
            c.fetchedSeq = sh->seq;
            for (auto& o : c.shown)
                if (o.seq <= sh->seq) o.inFlight = false;
        }
        ImageLayout(cb, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
        vkEndCommandBuffer(cb);
        const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.waitSemaphoreCount = si.commandBufferCount = si.signalSemaphoreCount = 1;
        si.pWaitSemaphores = &f.acquired;
        si.pWaitDstStageMask = &stage;
        si.pCommandBuffers = &cb;
        si.pSignalSemaphores = &s.drawn[index];
        vkResetFences(c.device, 1, &f.fence);
        std::lock_guard<std::mutex> queue(c.queueLock);
        r = vkQueueSubmit(c.queue, 1, &si, f.fence);
        if (r == VK_SUCCESS) {
            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = pi.swapchainCount = 1;
            pi.pWaitSemaphores = &s.drawn[index];
            pi.pSwapchains = &s.chain;
            pi.pImageIndices = &index;
            r = vkQueuePresentKHR(c.queue, &pi);
        }
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) r = CreateSwap();
    return r == VK_SUCCESS ? 1 : ClosePresent("vkQueuePresentKHR", r);
}

double GsVkWaitSeconds() { return g_waitSeconds; }

bool GsVkDescribeTimes(char* out, size_t size)
{
    if (!GpuTiming()) return false;
    std::snprintf(out, size, "desenho %.3fs/%llu envio %.3fs/%llu copia %.3fs/%llu clut %.3fs/%llu instantaneo %.3fs/%llu lista %.3fs/%llu 3d %.3fs/%llu volta %.3fs/%llu",
                  g_gpuSeconds[kGsVkDraw] + g_gpuSeconds[kGsVkDrawScreen], (unsigned long long)(g_gpuCount[kGsVkDraw] + g_gpuCount[kGsVkDrawScreen]), g_gpuSeconds[kGsVkUpload],
                  (unsigned long long)g_gpuCount[kGsVkUpload], g_gpuSeconds[kGsVkCopy], (unsigned long long)g_gpuCount[kGsVkCopy],
                  g_gpuSeconds[kGsVkClut], (unsigned long long)g_gpuCount[kGsVkClut], g_gpuSeconds[kTimeSnapshot],
                  (unsigned long long)g_gpuCount[kTimeSnapshot], g_gpuSeconds[kTimeArena], (unsigned long long)g_gpuCount[kTimeArena],
                  g_gpuSeconds[kTimeFill], (unsigned long long)g_gpuCount[kTimeFill], g_gpuSeconds[kTimeExport], (unsigned long long)g_gpuCount[kTimeExport]);
    return true;
}

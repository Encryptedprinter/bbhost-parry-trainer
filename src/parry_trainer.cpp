// SPDX-License-Identifier: GPL-3.0-or-later
// Parry Visualizer for bbhost: a gem over the enemy you are locked on to. Orange-red: a shot would not parry now.
// Blue-green: it would. Port of the Parry Visualizer for bbport (github.com/Encryptedprinter/bbport-parry-visualizer).
//
// How it works (game 1.09, Binary Ninja addresses = bbport's + 0x400000):
//   the parry window   the game puts SpEffect 50 ("can be broken by a gunshot") on an enemy while its attack can be
//                      parried by a shot. A hook on the function that adds effects (esi = effect, rdx = character)
//                      notes who gets effect 50. The enemy's own effect list tells how long it lasts.
//   the locked-on one  the lock-on manager's live candidate flagged 0x20
//   the camera         the game's camera manager: right, up, forward, position, field of view
// The gem is drawn once, on the CPU, in both colours, and copied into the finished picture each frame (a few rows of
// pixels with vkCmdCopyBufferToImage - no shaders). It reads the game's memory and never writes it.

#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "bbhost_plugin.h"

#define PT_VERSION "1.0.1-beta"

extern "C" {
BB_PLUGIN_EXPORT extern const BbPluginInfo bb_plugin_info = {
    29, BB_PLUGIN_OPT_IN, "parry_trainer", "Parry Visualizer", PT_VERSION, "Carver & Claude",
    "A gem over the enemy you are locked on to: orange-red, and blue-green while a gunshot would parry it."};

BB_PLUGIN_EXPORT extern const BbOption bb_plugin_options[] = {
    {BB_OPT_BOOL | BB_OPT_LIVE, "show", "Show the gem", "Turn the gem off without turning the plugin off.", "true"},
    {BB_OPT_FLOAT | BB_OPT_LIVE, "gem_height", "Gem height (m)", "Height above the lock-on point.", "0.75", -1.0, 3.0},
    {BB_OPT_FLOAT | BB_OPT_LIVE, "gem_size", "Gem size", "Pixels at 1080p.", "90", 8.0, 240.0},
    {BB_OPT_FLOAT | BB_OPT_LIVE, "brightness", "Gem brightness", "If the gem looks too dark or too bright.", "1.0", 0.1,
     4.0},
    {0}};
}

namespace {
const BbHostApi* g_api = nullptr;
constexpr uint64_t BN = 0x400000;  // bbport's addresses are the ELF's; Binary Ninja's sit 0x400000 higher
constexpr uint64_t ADD_EFFECT = 0x17E28D0 + BN;
// push rbp; mov rbp, rsp; push r15, r14, r13, r12, rbx; sub rsp, 0x88: 20 bytes, whole, none rip-relative
const unsigned char ADD_EFFECT_BYTES[20] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
                                           0x41, 0x54, 0x53, 0x48, 0x81, 0xec, 0x88, 0x00, 0x00, 0x00};
constexpr uint64_t LOCK_MANAGER = 0x553E860 + BN, WORLD_CHR_MAN = 0x553E878 + BN, CAMERA_MANAGER = 0x553E8F8 + BN;
constexpr int PARRY_WINDOW_EFFECT = 50;

// SpEffectParam row 50 (and 51, 55, 56, 60): its first 0x40 bytes.
const unsigned char ROW50[0x40] = {
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x80, 0xbf, 0x8f, 0xc2, 0xf5, 0x3c, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f,
    0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f,
    0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x80, 0x3f};

std::atomic<uint32_t> g_seq{0};
std::atomic<uint64_t> g_ring[4];
uint32_t g_seen_seq = 0;
uintptr_t g_row50 = 0;
ULONGLONG g_last_window = 0;
uint64_t g_windows_seen = 0;

std::atomic<bool> g_show{true};
std::atomic<float> g_height{0.75f}, g_size{90.0f}, g_bright{1.0f};

uintptr_t g_lock_manager = 0, g_world_chr_man = 0, g_camera_manager = 0;

// ---- reading the game's memory (pointers are the process's own; a bad one faults, caught here) ----
bool peek(uintptr_t address, void* out, size_t size) {
  if (address < 0x10000) return false;
  __try {
    std::memcpy(out, reinterpret_cast<const void*>(address), size);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
template <typename T>
bool get(uintptr_t address, T& out) {
  return peek(address, &out, sizeof(T));
}
float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

uintptr_t character(int32_t handle) {
  uintptr_t manager = 0, sizes = 0, table = 0, entries = 0, chr = 0;
  int32_t chunks = 0, count = 0;
  if (handle < 0 || !get(g_world_chr_man, manager) || !get(manager + 0x08, sizes) || !get(sizes + 0x18, chunks))
    return 0;
  const uint32_t chunk = (uint32_t(handle) >> 14) & 0x3F;
  if (int32_t(chunk) >= chunks + 2 || !get(manager + 0x850 + chunk * 8, table) || !table || !get(table, count))
    return 0;
  const int32_t index = handle & 0x3FFF;
  if (index >= count || !get(table + 8, entries) || !entries || !get(entries + uintptr_t(index) * 0x38, chr)) return 0;
  return chr;
}

template <typename F>
bool each_effect(uintptr_t chr, F f) {
  uintptr_t module = 0, entry = 0;
  if (!chr || !get(chr + 0x1C8, module) || !module || !get(module + 0x08, entry)) return false;
  for (int i = 0; i < 256 && entry; i++) {
    uint32_t flags = 0;
    uintptr_t row = 0;
    if (get(entry + 0x1C, flags) && !(flags & 0x800C0003) && get(entry + 0x48, row) && row && f(row)) return true;
    if (!get(entry + 0x58, entry)) break;
  }
  return false;
}

struct View {
  bool shown = false, window = false;
  float sx = 0, sy = 0;
};

View read_view(float aspect) {
  View v;
  uintptr_t manager = 0, node = 0, chosen = 0;
  if (!get(g_lock_manager, manager) || !get(manager + 0x08, node)) return v;
  for (int i = 0; i < 128 && node; i++) {
    uint8_t flags = 0;
    get(node + 0x90, flags);
    if ((flags & 0x20) && !chosen) chosen = node;
    if (!get(node + 0x80, node)) break;
  }
  uintptr_t proxy = 0;
  int32_t handle = -1;
  float point[4];
  if (!chosen || !get(chosen + 0x88, proxy) || !proxy || !get(proxy + 0x64, handle) || !peek(chosen, point, 16))
    return v;
  const uintptr_t chr = character(handle);

  const uint32_t seq = g_seq.load(std::memory_order_acquire);
  const uint32_t fresh = seq - g_seen_seq;
  for (uint32_t k = 0; k < fresh && k < 4; k++) {
    const uintptr_t who = uintptr_t(g_ring[(seq - k) & 3].load(std::memory_order_relaxed));
    if (!who) continue;
    if (who == chr) g_last_window = GetTickCount64();
    if (!g_row50)
      each_effect(who, [](uintptr_t row) {
        unsigned char head[0x40];
        if (peek(row, head, sizeof(head)) && std::memcmp(head, ROW50, sizeof(head)) == 0) {
          g_row50 = row;
          return true;
        }
        return false;
      });
  }
  g_seen_seq = seq;
  const bool has50 = g_row50 && each_effect(chr, [](uintptr_t row) { return row == g_row50; });
  v.window = has50 || (g_last_window != 0 && GetTickCount64() - g_last_window < 80);

  uintptr_t cameras = 0, camera = 0;
  float right[4], up[4], forward[4], cam[4], fov = 0;
  if (!get(g_camera_manager, cameras) || !get(cameras + 0x08, camera) || !peek(camera + 0x10, right, 16) ||
      !peek(camera + 0x20, up, 16) || !peek(camera + 0x30, forward, 16) || !peek(camera + 0x40, cam, 16) ||
      !get(camera + 0x50, fov))
    return v;
  const float world[3] = {point[0], point[1] + g_height.load(), point[2]};
  const float rel[3] = {world[0] - cam[0], world[1] - cam[1], world[2] - cam[2]};
  const float depth = dot3(rel, forward);
  if (depth < 0.05f || !(fov > 0.1f && fov < 3.0f)) return v;  // behind the camera: no gem
  const float t = std::tan(fov * 0.5f);
  v.sx = 0.5f + 0.5f * dot3(rel, right) / (depth * t * aspect);
  v.sy = 0.5f - 0.5f * dot3(rel, up) / (depth * t);
  v.shown = v.sx > -0.1f && v.sx < 1.1f && v.sy > -0.1f && v.sy < 1.1f;
  return v;
}

int add_effect_hook(BbHookCtx* ctx, void*) {
  if (uint32_t(ctx->arg[1]) == PARRY_WINDOW_EFFECT) {
    const uint32_t s = g_seq.load(std::memory_order_relaxed) + 1;
    g_ring[s & 3].store(ctx->arg[2], std::memory_order_relaxed);
    g_seq.store(s, std::memory_order_release);
  }
  return 0;  // the game's function runs as always
}

// ---- the gem, drawn on the CPU (same cut as the bbport version's shader, without the aura and the star) ----
struct Px {
  float r, g, b;
  bool on;
};

float rnd(float n) {
  const float x = std::sin(n * 12.9898f + 4.1414f) * 43758.5453f;
  return x - std::floor(x);
}

std::vector<Px> draw_gem(float size, bool open, int& w, int& h) {
  const float H = size * 0.5f, W = H * 0.42f, gy = -H * 0.18f, top = H + gy, bottom = H - gy;
  const float pad = 3.0f;
  w = int(std::ceil(2 * W + 2 * pad)) | 1;
  h = int(std::ceil(top + bottom + 2 * pad));
  std::vector<Px> img(size_t(w) * h);
  const float cx = w * 0.5f, cy = pad + top;  // the gem's centre (y down)
  const float base[3] = {open ? 0.10f : 1.0f, open ? 0.92f : 0.36f, open ? 0.85f : 0.08f};
  const float deep[3] = {open ? 0.00f : 0.30f, open ? 0.18f : 0.04f, open ? 0.22f : 0.01f};
  const float S = 12.0f, pk = 1.0f / W;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      const float qx = x + 0.5f - cx, qy = y + 0.5f - cy;
      const float nx = qx / W, ny = qy < 0 ? qy / top : qy / bottom;
      const float k = std::fabs(nx) + std::fabs(ny);
      Px& p = img[size_t(y) * w + x];
      if (k > 1.0f + pk * 2.0f) continue;
      p.on = true;
      if (k > 1.0f - pk * 0.5f) {  // the dark rim
        p.r = p.g = p.b = 0.02f;
        continue;
      }
      const float ang = std::atan2(ny, nx);
      const float fs = (ang + 3.14159265f) / 6.2831853f * S;
      const float fid = std::floor(fs), ff = fs - fid;
      const float mid = (fid + 0.5f) / S * 6.2831853f - 3.14159265f;
      const float ring = k < 0.36f ? 0.0f : (k < 0.68f ? 1.0f : 2.0f);
      float shade = 0.52f + 0.42f * (std::cos(mid) * -0.6f + std::sin(mid) * -0.8f) * (ring == 1.0f ? 0.8f : 1.0f) +
                    (rnd(fid + ring * 31.0f) - 0.5f) * 0.2f - (ring == 2.0f ? 0.07f : 0.0f);
      if (ring == 0.0f) shade = 0.9f;  // the table
      const float s = std::fmin(std::fmax(shade, 0.0f), 1.0f);
      float c[3];
      for (int i = 0; i < 3; i++) c[i] = deep[i] + (base[i] - deep[i]) * s + base[i] * std::pow(s, 4.0f) * 0.45f;
      const float r = std::sqrt(qx * qx + qy * qy);
      const float d1 = std::fmin(ff, 1.0f - ff) * (6.2831853f / S) * r;
      const float sseam = ring == 0.0f ? 0.0f : 1.0f - std::fmin(std::fmax((d1 - 0.35f) / 0.65f, 0.0f), 1.0f);
      const float d2 = std::fmin(std::fabs(k - 0.36f), std::fabs(k - 0.68f)) * W;
      const float rseam = 1.0f - std::fmin(std::fmax((d2 - 0.3f) / 0.7f, 0.0f), 1.0f);
      const float seam = std::fmax(sseam, rseam);
      for (int i = 0; i < 3; i++) c[i] = c[i] + (deep[i] * 0.5f - c[i]) * seam * 0.45f;
      const float gx = qx + W * 0.30f, gyy = qy + top * 0.50f;
      const float glint = std::exp(-(gx * gx + gyy * gyy) / (W * W * 0.03f));
      for (int i = 0; i < 3; i++) c[i] = c[i] + (1.0f - c[i]) * std::fmin(glint * 0.9f, 1.0f);
      p.r = c[0];
      p.g = c[1];
      p.b = c[2];
    }
  return img;
}

// ---- pixel formats ----
uint16_t half(float f) {
  uint32_t x;
  std::memcpy(&x, &f, 4);
  const uint32_t sign = (x >> 16) & 0x8000;
  int32_t e = int32_t((x >> 23) & 0xff) - 127 + 15;
  uint32_t m = x & 0x7fffff;
  if (e <= 0) return uint16_t(sign);
  if (e >= 31) return uint16_t(sign | 0x7bff);
  return uint16_t(sign | (e << 10) | (m >> 13));
}
uint32_t uf(float f, int mbits) {  // unsigned small float with 5-bit exponent
  if (!(f > 0)) return 0;
  uint32_t x;
  std::memcpy(&x, &f, 4);
  int32_t e = int32_t((x >> 23) & 0xff) - 127 + 15;
  uint32_t m = (x & 0x7fffff) >> (23 - mbits);
  if (e <= 0) return 0;
  if (e >= 31) return (30u << mbits) | ((1u << mbits) - 1);
  return (uint32_t(e) << mbits) | m;
}
float to_linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
uint32_t u8(float c) { return uint32_t(std::fmin(std::fmax(c, 0.0f), 1.0f) * 255.0f + 0.5f); }

// Bytes per pixel and the encoding of one pixel; 0 = a format this plugin does not write.
int pixel_bytes(uint32_t format) {
  switch (format) {
    case VK_FORMAT_R16G16B16A16_SFLOAT: return 8;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return 4;
    default: return 0;
  }
}
void encode(uint32_t format, const Px& p, float bright, uint8_t* out) {
  // The gem's colours are display (sRGB) colours: float formats get them in linear light.
  const float lr = to_linear(p.r) * bright, lg = to_linear(p.g) * bright, lb = to_linear(p.b) * bright;
  const float sr = std::pow(std::fmin(lr, 1.0f), 1 / 2.2f), sg = std::pow(std::fmin(lg, 1.0f), 1 / 2.2f),
              sb = std::pow(std::fmin(lb, 1.0f), 1 / 2.2f);
  switch (format) {
    case VK_FORMAT_R16G16B16A16_SFLOAT: {
      const uint16_t v[4] = {half(lr), half(lg), half(lb), half(1.0f)};
      std::memcpy(out, v, 8);
      break;
    }
    case VK_FORMAT_R32G32B32A32_SFLOAT: {
      const float v[4] = {lr, lg, lb, 1.0f};
      std::memcpy(out, v, 16);
      break;
    }
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: {
      const uint32_t v = uf(lr, 6) | (uf(lg, 6) << 11) | (uf(lb, 5) << 22);
      std::memcpy(out, &v, 4);
      break;
    }
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB: {
      const uint32_t v = u8(sr) | (u8(sg) << 8) | (u8(sb) << 16) | 0xff000000u;
      std::memcpy(out, &v, 4);
      break;
    }
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB: {
      const uint32_t v = u8(sb) | (u8(sg) << 8) | (u8(sr) << 16) | 0xff000000u;
      std::memcpy(out, &v, 4);
      break;
    }
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32: {
      auto q = [](float c) { return uint32_t(std::fmin(std::fmax(c, 0.0f), 1.0f) * 1023.0f + 0.5f); };
      const bool bgr = format == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
      const uint32_t v = (bgr ? q(sr) : q(sb)) | (q(sg) << 10) | ((bgr ? q(sb) : q(sr)) << 20) | (3u << 30);
      std::memcpy(out, &v, 4);
      break;
    }
  }
}

// ---- Vulkan: one staging buffer holding both gems, rows of pixels copied into the picture ----
struct Vk {
  bool loaded = false, failed = false;
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkCreateBuffer CreateBuffer;
  PFN_vkDestroyBuffer DestroyBuffer;
  PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
  PFN_vkAllocateMemory AllocateMemory;
  PFN_vkFreeMemory FreeMemory;
  PFN_vkBindBufferMemory BindBufferMemory;
  PFN_vkMapMemory MapMemory;
  PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
  PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage;
  VkPhysicalDeviceMemoryProperties memory_properties;
} g_vk;

struct Span {
  int x0, w;  // in the gem's own pixels
  VkDeviceSize offset;
};
struct GemSet {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint32_t format = 0;
  float size = 0, bright = 0;
  int w = 0, h = 0;
  std::vector<Span> rows[2];  // [closed, open]
  uint64_t made_frame = 0;
};
GemSet g_gems;
struct Retired {
  VkBuffer buffer;
  VkDeviceMemory memory;
  uint64_t free_at;
};
std::vector<Retired> g_retired;
uint64_t g_frame = 0;

bool load_vk(const BbRenderDevice* d) {
  if (g_vk.loaded || g_vk.failed) return g_vk.loaded;
  g_vk.device = VkDevice(d->device);
  auto dev = [&](const char* n) { return d->get_device_proc_addr(d->device, n); };
  g_vk.CreateBuffer = PFN_vkCreateBuffer(dev("vkCreateBuffer"));
  g_vk.DestroyBuffer = PFN_vkDestroyBuffer(dev("vkDestroyBuffer"));
  g_vk.GetBufferMemoryRequirements = PFN_vkGetBufferMemoryRequirements(dev("vkGetBufferMemoryRequirements"));
  g_vk.AllocateMemory = PFN_vkAllocateMemory(dev("vkAllocateMemory"));
  g_vk.FreeMemory = PFN_vkFreeMemory(dev("vkFreeMemory"));
  g_vk.BindBufferMemory = PFN_vkBindBufferMemory(dev("vkBindBufferMemory"));
  g_vk.MapMemory = PFN_vkMapMemory(dev("vkMapMemory"));
  g_vk.CmdPipelineBarrier = PFN_vkCmdPipelineBarrier(dev("vkCmdPipelineBarrier"));
  g_vk.CmdCopyBufferToImage = PFN_vkCmdCopyBufferToImage(dev("vkCmdCopyBufferToImage"));
  auto props = PFN_vkGetPhysicalDeviceMemoryProperties(
      d->get_instance_proc_addr(d->instance, "vkGetPhysicalDeviceMemoryProperties"));
  if (!g_vk.CreateBuffer || !g_vk.DestroyBuffer || !g_vk.GetBufferMemoryRequirements || !g_vk.AllocateMemory ||
      !g_vk.FreeMemory || !g_vk.BindBufferMemory || !g_vk.MapMemory || !g_vk.CmdPipelineBarrier ||
      !g_vk.CmdCopyBufferToImage || !props) {
    g_api->log("parry_trainer: Vulkan functions missing, no gem");
    g_vk.failed = true;
    return false;
  }
  props(VkPhysicalDevice(d->physical_device), &g_vk.memory_properties);
  g_vk.loaded = true;
  return true;
}

bool make_gems(uint32_t format, float size, float bright, uint32_t frames_in_flight) {
  const int bpp = pixel_bytes(format);
  if (!bpp) return false;
  GemSet set;
  set.format = format;
  set.size = size;
  set.bright = bright;
  std::vector<uint8_t> bytes;
  for (int open = 0; open < 2; open++) {
    int w, h;
    const std::vector<Px> img = draw_gem(size, open != 0, w, h);
    set.w = w;
    set.h = h;
    for (int y = 0; y < h; y++) {
      int a = -1, b = -1;
      for (int x = 0; x < w; x++)
        if (img[size_t(y) * w + x].on) {
          if (a < 0) a = x;
          b = x;
        }
      if (a < 0) {
        set.rows[open].push_back({0, 0, 0});
        continue;
      }
      while (bytes.size() % 16) bytes.push_back(0);  // copies want offsets aligned to the texel size
      set.rows[open].push_back({a, b - a + 1, VkDeviceSize(bytes.size())});
      for (int x = a; x <= b; x++) {
        uint8_t px[16];
        encode(format, img[size_t(y) * w + x], bright, px);
        bytes.insert(bytes.end(), px, px + bpp);
      }
    }
  }
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = std::max<VkDeviceSize>(bytes.size(), 16);
  bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (g_vk.CreateBuffer(g_vk.device, &bi, nullptr, &set.buffer) != VK_SUCCESS) return false;
  VkMemoryRequirements req;
  g_vk.GetBufferMemoryRequirements(g_vk.device, set.buffer, &req);
  uint32_t type = UINT32_MAX;
  const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  for (uint32_t i = 0; i < g_vk.memory_properties.memoryTypeCount; i++)
    if ((req.memoryTypeBits & (1u << i)) && (g_vk.memory_properties.memoryTypes[i].propertyFlags & want) == want) {
      type = i;
      break;
    }
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = type;
  void* map = nullptr;
  if (type == UINT32_MAX || g_vk.AllocateMemory(g_vk.device, &ai, nullptr, &set.memory) != VK_SUCCESS ||
      g_vk.BindBufferMemory(g_vk.device, set.buffer, set.memory, 0) != VK_SUCCESS ||
      g_vk.MapMemory(g_vk.device, set.memory, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS) {
    if (set.memory) g_vk.FreeMemory(g_vk.device, set.memory, nullptr);
    g_vk.DestroyBuffer(g_vk.device, set.buffer, nullptr);
    return false;
  }
  std::memcpy(map, bytes.data(), bytes.size());  // stays mapped and never changes: nothing to synchronise
  if (g_gems.buffer)  // the GPU may still read the old one for a few frames
    g_retired.push_back({g_gems.buffer, g_gems.memory, g_frame + frames_in_flight + 2});
  g_gems = std::move(set);
  g_api->log("parry_trainer: gems ready, format %u, %dx%d px, %zu bytes", format, g_gems.w, g_gems.h, bytes.size());
  return true;
}

void render_hook(const BbRenderCall* call, void*) {
  ++g_frame;
  for (size_t i = 0; i < g_retired.size();)
    if (g_retired[i].free_at <= g_frame) {
      g_vk.DestroyBuffer(g_vk.device, g_retired[i].buffer, nullptr);
      g_vk.FreeMemory(g_vk.device, g_retired[i].memory, nullptr);
      g_retired[i] = g_retired.back();
      g_retired.pop_back();
    } else {
      i++;
    }
  const BbRenderImage& pic = call->picture;
  static bool told = false;
  if (!told && pic.image) {
    told = true;
    g_api->log("parry_trainer: picture %ux%u format %u layout %u usage 0x%x flags %u", pic.width, pic.height,
               pic.format, pic.layout, pic.usage, pic.flags);
    if (!pixel_bytes(pic.format)) g_api->log("parry_trainer: picture format %u not supported, no gem", pic.format);
    if (!(pic.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) g_api->log("parry_trainer: picture is not a copy target, no gem");
  }
  if (!pic.image || !pic.width || !pic.height || !g_show.load() || !pixel_bytes(pic.format) ||
      !(pic.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) || !load_vk(call->device))
    return;
  if (!g_lock_manager) return;
  const View v = read_view(float(pic.width) / float(pic.height));
  if (!v.shown) return;
  const float size = std::round(g_size.load() * float(pic.height) / 1080.0f);
  const float bright = g_bright.load();
  if (!g_gems.buffer || g_gems.format != pic.format || g_gems.size != size || g_gems.bright != bright)
    if (!make_gems(pic.format, size, bright, call->device->frames_in_flight)) return;

  const int open = v.window ? 1 : 0;
  const int left = int(std::lround(v.sx * pic.width)) - g_gems.w / 2;
  const int topy = int(std::lround(v.sy * pic.height)) - int(std::lround(g_gems.h * 0.5f + size * 0.09f));
  std::vector<VkBufferImageCopy> regions;
  regions.reserve(g_gems.h);
  const int bpp = pixel_bytes(pic.format);
  for (int y = 0; y < g_gems.h; y++) {
    const Span& s = g_gems.rows[open][y];
    const int iy = topy + y;
    if (!s.w || iy < 0 || iy >= int(pic.height)) continue;
    int x0 = left + s.x0, w = s.w;
    VkDeviceSize off = s.offset;
    if (x0 < 0) {
      off += VkDeviceSize(-x0) * bpp;
      w += x0;
      x0 = 0;
    }
    if (x0 + w > int(pic.width)) w = int(pic.width) - x0;
    if (w <= 0) continue;
    VkBufferImageCopy r{};
    r.bufferOffset = off;
    r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    r.imageSubresource.layerCount = 1;
    r.imageOffset = {x0, iy, 0};
    r.imageExtent = {uint32_t(w), 1, 1};
    regions.push_back(r);
  }
  if (regions.empty()) return;
  VkCommandBuffer cb = VkCommandBuffer(call->command_buffer);
  const VkImageLayout old_layout = VkImageLayout(pic.layout);
  const bool general = old_layout == VK_IMAGE_LAYOUT_GENERAL;
  const VkImageLayout copy_layout = general ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.oldLayout = old_layout;
  b.newLayout = copy_layout;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = VkImage(pic.image);
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  g_vk.CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                          nullptr, 1, &b);
  g_vk.CmdCopyBufferToImage(cb, g_gems.buffer, VkImage(pic.image), copy_layout, uint32_t(regions.size()),
                            regions.data());
  b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  b.oldLayout = copy_layout;
  b.newLayout = old_layout;
  g_vk.CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                          nullptr, 1, &b);
}

float to_float(const char* s, float def) {
  if (!s || !*s) return def;
  return float(std::atof(s));
}
void read_options() {
  const char* show = g_api->config("parry_trainer.show");
  g_show = !(show && std::strcmp(show, "false") == 0);
  g_height = to_float(g_api->config("parry_trainer.gem_height"), 0.75f);
  g_size = std::fmin(std::fmax(to_float(g_api->config("parry_trainer.gem_size"), 90.0f), 8.0f), 240.0f);
  g_bright = std::fmin(std::fmax(to_float(g_api->config("parry_trainer.brightness"), 1.0f), 0.1f), 4.0f);
}
void on_option(const char* key, const char* value, void*) {
  if (!key || !value) return;
  if (!std::strcmp(key, "show")) g_show = std::strcmp(value, "false") != 0;
  if (!std::strcmp(key, "gem_height")) g_height = to_float(value, 0.75f);
  if (!std::strcmp(key, "gem_size")) g_size = std::fmin(std::fmax(to_float(value, 90.0f), 8.0f), 240.0f);
  if (!std::strcmp(key, "brightness")) g_bright = std::fmin(std::fmax(to_float(value, 1.0f), 0.1f), 4.0f);
}
}  // namespace

extern "C" {
BB_PLUGIN_EXPORT int bb_plugin_init(const BbHostApi* api) {
  g_api = api;
  return 0;
}

BB_PLUGIN_EXPORT int bb_plugin_image(const BbHostApi* api) {
  g_api = api;
  if (!api->eboot_is_109()) {
    api->log("parry_trainer: not the 1.09 game, off");
    return 0;
  }
  unsigned char now[sizeof(ADD_EFFECT_BYTES)] = {};
  if (api->read(ADD_EFFECT, now, sizeof(now)) != 0 || std::memcmp(now, ADD_EFFECT_BYTES, sizeof(now)) != 0) {
    api->log("parry_trainer: the effect function is not where it should be, off");
    return 0;
  }
  g_lock_manager = uintptr_t(api->guest_addr(LOCK_MANAGER));
  g_world_chr_man = uintptr_t(api->guest_addr(WORLD_CHR_MAN));
  g_camera_manager = uintptr_t(api->guest_addr(CAMERA_MANAGER));
  read_options();
  api->on_option("parry_trainer", on_option, nullptr);
  const int hooked = api->hook2(ADD_EFFECT, ADD_EFFECT_BYTES, sizeof(ADD_EFFECT_BYTES), add_effect_hook, nullptr);
  const int rendered = api->on_render("parry_trainer", BB_RENDER_AFTER_UPSCALE, render_hook, nullptr);
  api->log("parry_trainer %s: hook %d, render %d, lock-on manager at 0x%llx", PT_VERSION, hooked, rendered,
           (unsigned long long)g_lock_manager);
  return 0;
}
}

#include "imaging.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define TINYEXR_USE_MINIZ 0
#define TINYEXR_USE_STB_ZLIB 1
#define TINYEXR_IMPLEMENTATION
#include <stb_image.h>
#include <stb_image_write.h>
#include <tinyexr.h>
#include <glm/glm.hpp>
#include "logger.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <random>

// NASA SVS Deep Star Maps 2020 (plate carree / equirectangular):
//   u in [0, 1): longitude (360 deg), centered at RA 0h (u=0.5), RA increasing left
//                (matches looking outward from inside the celestial sphere, un-mirrored)
//   v in [0, 1]: colatitude (180 deg), v=0 North Celestial Pole (+90), v=1 South (-90)
glm::vec2 direction_to_equirectangular(const glm::vec3& dir) {
  constexpr float kPi = std::numbers::pi_v<float>;
  constexpr float kTwoPi = 2.0f * kPi;
  float lon = std::atan2(dir.x, dir.z);  // [-pi, pi]
  float u = lon / kTwoPi + 0.5f;         // [0, 1]
  float v = std::acos(std::clamp(dir.y, -1.0f, 1.0f)) / kPi;  // [0, 1]
  return {u, v};
}

void equirectangular_basis(const glm::vec2& position,
                           glm::vec3& right,
                           glm::vec3& up,
                           glm::vec3& forward) {
  constexpr float kPi = std::numbers::pi_v<float>;
  float lon = (position.x - 0.5f) * 2.0f * kPi;
  float lat = (0.5f - std::clamp(position.y, 0.0f, 1.0f)) * kPi;

  float cl = std::cos(lon);
  float sl = std::sin(lon);
  float cd = std::cos(lat);
  float sd = std::sin(lat);

  // Pole-safe orthonormal tangent basis looking outward at (lon, lat)
  forward = glm::vec3{cd * sl, sd, cd * cl};
  right = glm::vec3{cl, 0.0f, -sl};
  up = glm::vec3{-sd * sl, cd, -sd * cl};
}

// Precompute rectilinear (pinhole / gnomonic) tangent-plane coordinates per pixel.
// Straight great circles (e.g. the Milky Way) stay straight with zero lens distortion.
void init_sensor(Sensor& sensor) {
  constexpr float kPi = std::numbers::pi_v<float>;
  float aspect = static_cast<float>(sensor.width) /
                 static_cast<float>(std::max(1u, sensor.height));
  float tan_half_y = std::tan(0.5f * sensor.fov_y_deg * (kPi / 180.0f));
  float tan_half_x = tan_half_y * aspect;

  sensor.samples.resize(static_cast<size_t>(sensor.width) * sensor.height);
  for (uint32_t i = 0; i < sensor.height; ++i) {
    float ndc_y = 1.0f - 2.0f * ((i + 0.5f) / static_cast<float>(sensor.height));
    float ty = ndc_y * tan_half_y;
    for (uint32_t j = 0; j < sensor.width; ++j) {
      float ndc_x = 2.0f * ((j + 0.5f) / static_cast<float>(sensor.width)) - 1.0f;
      float tx = ndc_x * tan_half_x;
      sensor.samples[static_cast<size_t>(i) * sensor.width + j] = {{tx, ty}, 1.0f};
    }
  }
}

glm::vec3 sample_image(const Image& image, const glm::vec2& uv) {
  if (image.width == 0 || image.height == 0 || image.buffer.empty()) return {0.0f, 0.0f, 0.0f};

  // Wrap longitude u in [0, 1); clamp latitude v in [0, 1] so poles never wrap
  float u = uv.x - std::floor(uv.x);
  float v = std::clamp(uv.y, 0.0f, 1.0f);

  float fx = u * static_cast<float>(image.width) - 0.5f;
  float fy = v * static_cast<float>(image.height) - 0.5f;

  int w = static_cast<int>(image.width);
  int h = static_cast<int>(image.height);

  int x0 = static_cast<int>(std::floor(fx));
  int y0 = static_cast<int>(std::floor(fy));
  float tx = fx - static_cast<float>(x0);
  float ty = fy - static_cast<float>(y0);

  x0 = ((x0 % w) + w) % w;
  int x1 = (x0 + 1) % w;
  int cy0 = std::clamp(y0, 0, h - 1);
  int cy1 = std::clamp(y0 + 1, 0, h - 1);

  auto fetch = [&](int x, int y) -> glm::vec3 {
    size_t idx = (static_cast<size_t>(y) * image.width + static_cast<size_t>(x)) * 3;
    return {image.buffer[idx], image.buffer[idx + 1], image.buffer[idx + 2]};
  };

  glm::vec3 c00 = fetch(x0, cy0);
  glm::vec3 c10 = fetch(x1, cy0);
  glm::vec3 c01 = fetch(x0, cy1);
  glm::vec3 c11 = fetch(x1, cy1);

  glm::vec3 top = c00 * (1.0f - tx) + c10 * tx;
  glm::vec3 bot = c01 * (1.0f - tx) + c11 * tx;
  return top * (1.0f - ty) + bot * ty;
}

void direct_pixel_expose(glm::vec3& outColor,
                         const glm::vec2& position,
                         const Sample& sample,
                         const Image& skybox,
                         const float exposureTime,
                         const uint32_t num_rays) {
  static thread_local std::mt19937 rng{std::random_device{}()};

  glm::vec3 right, up, forward;
  equirectangular_basis(position, right, up, forward);

  glm::vec3 dir = glm::normalize(forward + sample.position.x * right + sample.position.y * up);
  glm::vec3 radiance = sample_image(skybox, direction_to_equirectangular(dir));

  float scale = 1.0f / std::sqrt(static_cast<float>(std::max(1u, num_rays)));
  glm::vec3 signal = radiance * sample.sensitivity * exposureTime;
  std::normal_distribution<float> noise(0.0f, 0.0005f * exposureTime * scale);
  outColor = glm::max(signal + glm::vec3{noise(rng), noise(rng), noise(rng)}, 0.0f);
}

void raycast_pixel_expose(glm::vec3& outColor,
                          const glm::vec2& position,
                          const Sample& sample,
                          const Image& skybox,
                          float exposureTime,
                          uint32_t num_rays,
                          const glm::vec2& pixel_span) {
  static thread_local std::mt19937 rng{std::random_device{}()};
  std::uniform_real_distribution<float> jitter(-0.5f, 0.5f);
  std::normal_distribution<float> read_noise(0.0f, 0.003f);
  std::normal_distribution<float> shot_noise(0.0f, 0.8f);

  glm::vec3 right, up, forward;
  equirectangular_basis(position, right, up, forward);

  if (num_rays == 0) {
    num_rays = std::max(1u, static_cast<uint32_t>(exposureTime * 16.0f));
  }

  glm::vec3 accum{0.0f};
  for (uint32_t r = 0; r < num_rays; ++r) {
    float tx = sample.position.x + jitter(rng) * pixel_span.x;
    float ty = sample.position.y + jitter(rng) * pixel_span.y;
    glm::vec3 dir = glm::normalize(forward + tx * right + ty * up);
    glm::vec3 radiance = sample_image(skybox, direction_to_equirectangular(dir));
    glm::vec3 shot = radiance * glm::vec3{shot_noise(rng), shot_noise(rng), shot_noise(rng)};
    glm::vec3 read{read_noise(rng), read_noise(rng), read_noise(rng)};
    accum += radiance + shot + read;
  }

  outColor = glm::max((accum / static_cast<float>(num_rays)) * exposureTime, 0.0f);
}

void expose_rect(const glm::vec2& position,
                 const Sensor& sensor,
                 const Image& skybox,
                 uint32_t x,
                 uint32_t y,
                 uint32_t w,
                 uint32_t h,
                 Image& image,
                 const float exposureTime,
                 const uint32_t num_rays) {
  x = std::min(x, sensor.width);
  y = std::min(y, sensor.height);
  w = std::min(w, sensor.width - x);
  h = std::min(h, sensor.height - y);

  constexpr float kPi = std::numbers::pi_v<float>;
  float aspect = static_cast<float>(sensor.width) /
                 static_cast<float>(std::max(1u, sensor.height));
  float tan_half_y = std::tan(0.5f * sensor.fov_y_deg * (kPi / 180.0f));
  float tan_half_x = tan_half_y * aspect;
  glm::vec2 pixel_span{
      (2.0f * tan_half_x) / static_cast<float>(std::max(1u, sensor.width)),
      (2.0f * tan_half_y) / static_cast<float>(std::max(1u, sensor.height)),
  };

  image.width = w;
  image.height = h;
  image.buffer.resize(static_cast<size_t>(image.width) * image.height * 3);

  for (uint32_t row = 0; row < h; ++row) {
    for (uint32_t col = 0; col < w; ++col) {
      const auto& sample =
          sensor.samples[static_cast<size_t>(y + row) * sensor.width + (x + col)];
      glm::vec3 val{0.0f};
#ifdef SS_RAYCAST
      raycast_pixel_expose(val, position, sample, skybox, exposureTime, num_rays, pixel_span);
#else
      direct_pixel_expose(val, position, sample, skybox, exposureTime,
                          num_rays == 0 ? 1u : num_rays);
#endif

      size_t idx = (static_cast<size_t>(row) * image.width + col) * 3;
      image.buffer[idx] = val.r;
      image.buffer[idx + 1] = val.g;
      image.buffer[idx + 2] = val.b;
    }
  }
}

void expose(const glm::vec2& position,
            const Sensor& sensor,
            const Image& skybox,
            Image& image,
            const float exposureTime) {
  expose_rect(position, sensor, skybox, 0, 0, sensor.width, sensor.height, image, exposureTime, 0);
}

void capture(const glm::vec2& position,
             const Sensor& sensor,
             const Image& skybox,
             Image& image,
             float exposure_time,
             ImageRequest& request) {
  Image exposed;
  expose(position, sensor, skybox, exposed, exposure_time);

  // Sensor hemisphere covers [position - {0.25, 0.5}, position + {0.25, 0.5}]
  glm::vec2 sensor_tl = position - glm::vec2{0.25f, 0.5f};
  glm::vec2 sensor_br = position + glm::vec2{0.25f, 0.5f};
  glm::vec2 span = sensor_br - sensor_tl;

  glm::vec2 uv0 = glm::clamp((request.topLeft - sensor_tl) / span, 0.0f, 1.0f);
  glm::vec2 uv1 =
      glm::clamp((request.bottomRight - sensor_tl) / span, 0.0f, 1.0f);

  uint32_t x0 = static_cast<uint32_t>(uv0.x * exposed.width);
  uint32_t y0 = static_cast<uint32_t>(uv0.y * exposed.height);
  uint32_t x1 = std::max(x0 + 1, static_cast<uint32_t>(uv1.x * exposed.width));
  uint32_t y1 = std::max(y0 + 1, static_cast<uint32_t>(uv1.y * exposed.height));

  image.width = x1 - x0;
  image.height = y1 - y0;
  image.buffer.resize(image.width * image.height * 3);

  for (uint32_t y = 0; y < image.height; ++y) {
    for (uint32_t x = 0; x < image.width; ++x) {
      size_t src_idx = ((y0 + y) * exposed.width + (x0 + x)) * 3;
      size_t dst_idx = (y * image.width + x) * 3;
      image.buffer[dst_idx] = exposed.buffer[src_idx];
      image.buffer[dst_idx + 1] = exposed.buffer[src_idx + 1];
      image.buffer[dst_idx + 2] = exposed.buffer[src_idx + 2];
    }
  }
}

void load_image(const std::filesystem::path& path, Image& image) {
  int w, h, c;
  if (path.extension() == ".exr") {
    float* rgba = nullptr;
    const char* err = nullptr;
    int ret = LoadEXR(&rgba, &w, &h, path.string().c_str(), &err);
    SS_ASSERT(ret == TINYEXR_SUCCESS, "Failed to load EXR {}: {}",
              path.string(), err ? err : "");
    image.width = static_cast<uint32_t>(w);
    image.height = static_cast<uint32_t>(h);
    image.buffer.resize(static_cast<size_t>(w) * h * 3);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
      float r = rgba[i * 4 + 0];
      float g = rgba[i * 4 + 1];
      float b = rgba[i * 4 + 2];
      image.buffer[i * 3 + 0] = std::isfinite(r) ? std::max(0.0f, r) : 0.0f;
      image.buffer[i * 3 + 1] = std::isfinite(g) ? std::max(0.0f, g) : 0.0f;
      image.buffer[i * 3 + 2] = std::isfinite(b) ? std::max(0.0f, b) : 0.0f;
    }
    free(rgba);
    return;
  }
  uint8_t* data = stbi_load(path.string().c_str(), &w, &h, &c, 3);
  SS_ASSERT(data != nullptr, "Failed to load image: {}", path.string());
  image.width = static_cast<uint32_t>(w);
  image.height = static_cast<uint32_t>(h);
  image.buffer.resize(static_cast<size_t>(w) * h * 3);
  for (size_t i = 0; i < image.buffer.size(); ++i) {
    // Convert sRGB 8-bit fallback textures to linear so tone_mapping doesn't double-gamma
    image.buffer[i] = std::pow(data[i] / 255.0f, 2.2f);
  }
  stbi_image_free(data);
}

void tone_mapping(const Image& image, std::vector<uint8_t>& out) {
  out.resize(image.buffer.size());

  // Auto-exposure based on mean luminance
  double sum = 0.0;
  for (float v : image.buffer) sum += std::max(0.0f, v);
  float mean = static_cast<float>(sum / std::max<size_t>(1, image.buffer.size()));
  float gain = (mean > 1e-6f) ? (0.05f / mean) : 1.0f;

  for (size_t i = 0; i < image.buffer.size(); ++i) {
    float x = std::max(0.0f, image.buffer[i]) * gain;
    float mapped = x / (1.0f + x);  // Reinhard tone mapping
    float gamma = std::pow(mapped, 1.0f / 2.2f);
    out[i] = static_cast<uint8_t>(std::clamp(gamma * 255.0f, 0.0f, 255.0f));
  }
}

std::vector<uint8_t> encode_ppm(const Image& image) {
  char hdr[64];
  int hlen = std::snprintf(hdr, sizeof(hdr), "P6\n%u %u\n255\n", image.width, image.height);
  std::vector<uint8_t> rgb;
  tone_mapping(image, rgb);

  std::vector<uint8_t> out;
  out.reserve(static_cast<size_t>(hlen) + rgb.size());
  out.insert(out.end(), reinterpret_cast<uint8_t*>(hdr), reinterpret_cast<uint8_t*>(hdr) + hlen);
  out.insert(out.end(), rgb.begin(), rgb.end());
  return out;
}

void save_image(const std::filesystem::path& path, const Image& image) {
  std::vector<uint8_t> out;
  tone_mapping(image, out);
  int ok = stbi_write_png(path.string().c_str(), image.width, image.height, 3,
                          out.data(), image.width * 3);
  SS_ASSERT(ok != 0, "Failed to save image: {}", path.string());
}

#ifdef SS_FEATURE_VULKAN
// implement vulkan based ray casting here
#endif

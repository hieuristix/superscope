#pragma once
#include <cstdint>
#include <filesystem>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

struct Image {
  uint32_t width{0};
  uint32_t height{0};
  std::vector<float> buffer{};
};

struct Sample {
  glm::vec2 position{0, 0};
  float sensitivity{0.0f};
};

struct Sensor {
  uint32_t width{128};
  uint32_t height{128};
  float fov_y_deg{60.0f};
  std::vector<Sample> samples{};
};

struct ImageRequest {
  glm::vec2 topLeft;
  glm::vec2 bottomRight;
};

// convert a 3D unit ray on the celestial sphere to equirectangular (u, v) in [0, 1]^2
glm::vec2 direction_to_equirectangular(const glm::vec3& dir);

// build an orthonormal camera basis (right, up, forward) pointing at equirectangular (u, v)
void equirectangular_basis(const glm::vec2& position,
                           glm::vec3& right,
                           glm::vec3& up,
                           glm::vec3& forward);

// initialize the rectilinear (pinhole) sensor tangent grid for zero lens distortion
void init_sensor(Sensor& sensor);

// bilinearly sample an equirectangular skybox (wraps horizontally in u, clamps poles in v)
glm::vec3 sample_image(const Image& image, const glm::vec2& uv);

void direct_pixel_expose(glm::vec3& outColor,
                         const glm::vec2& position,
                         const Sample& sample,
                         const Image& skybox,
                         float exposureTime,
                         uint32_t num_rays = 1);

void raycast_pixel_expose(glm::vec3& outColor,
                          const glm::vec2& position,
                          const Sample& sample,
                          const Image& skybox,
                          float exposureTime,
                          uint32_t num_rays = 0,
                          const glm::vec2& pixel_span = {0.0f, 0.0f});

// perform ray-casting for given the sensor location the output
// image that accumulate according to the exposure time
void expose(const glm::vec2& position,
            const Sensor& sensor,
            const Image& skybox,
            Image& image,
            float exposure_time);

// render only the sub-rectangle [x, x+w) x [y, y+h) of the rectilinear sensor
void expose_rect(const glm::vec2& position,
                 const Sensor& sensor,
                 const Image& skybox,
                 uint32_t x,
                 uint32_t y,
                 uint32_t w,
                 uint32_t h,
                 Image& image,
                 float exposure_time,
                 uint32_t num_rays = 0);

void capture(const glm::vec2& position,
             const Sensor& sensor,
             const Image& skybox,
             Image& image,
             float exposure_time,
             ImageRequest& request);

void load_image(const std::filesystem::path& path, Image& image);

void tone_mapping(const Image& image, std::vector<uint8_t>& out);

// tone-map an rgb image and encode it as a binary ppm (p6) byte buffer
std::vector<uint8_t> encode_ppm(const Image& image);

void save_image(const std::filesystem::path& path, const Image& image);

#ifdef SS_FEATURE_VULKAN
// implement vulkan based ray casting here
#endif

// TensorFlow Lite Micro backend of ChainsawModel (based on chainsaw_adc_firmware r3).
// Built only with -DML_DETECTOR=1, so the existing LoRa builds need no TFLite library.
#if defined(ML_DETECTOR) && ML_DETECTOR
#include "ml/chainsaw_model.h"
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <cmath>
#include "ml/feature_config.h"
#include "ml/chainsaw_model_data.h"   // g_chainsaw_model (v2, 45688 B); include in ONE .cpp
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"

namespace {
constexpr size_t kArenaSize = 112 * 1024;  // r3 on ESP32-C6: enough for this model
tflite::MicroInterpreter* g_interpreter = nullptr;
TfLiteTensor* g_input = nullptr;
TfLiteTensor* g_output = nullptr;
}  // namespace

bool ChainsawModel::begin() {
  const tflite::Model* model = tflite::GetModel(g_chainsaw_model);
  if (model->version() != TFLITE_SCHEMA_VERSION) {
    Serial.println("ML_INIT_ERROR model schema mismatch");
    return false;
  }
  static tflite::MicroMutableOpResolver<9> resolver;
  if (resolver.AddConv2D() != kTfLiteOk || resolver.AddDepthwiseConv2D() != kTfLiteOk ||
      resolver.AddMean() != kTfLiteOk || resolver.AddFullyConnected() != kTfLiteOk ||
      resolver.AddLogistic() != kTfLiteOk || resolver.AddMul() != kTfLiteOk ||
      resolver.AddSub() != kTfLiteOk || resolver.AddReshape() != kTfLiteOk ||
      resolver.AddQuantize() != kTfLiteOk) {
    Serial.println("ML_INIT_ERROR op resolver");
    return false;
  }
  auto* arena = static_cast<uint8_t*>(
      heap_caps_aligned_alloc(16, kArenaSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (!arena) {
    Serial.println("ML_INIT_ERROR cannot allocate tensor arena");
    return false;
  }
  static tflite::MicroInterpreter interpreter(model, resolver, arena, kArenaSize);
  if (interpreter.AllocateTensors() != kTfLiteOk) {
    Serial.println("ML_INIT_ERROR AllocateTensors");
    return false;
  }
  g_interpreter = &interpreter;
  g_input = interpreter.input(0);
  g_output = interpreter.output(0);
  const bool ok =
      g_input->type == kTfLiteInt8 && g_output->type == kTfLiteInt8 &&
      g_input->dims->size == 4 && g_input->dims->data[0] == 1 &&
      g_input->dims->data[1] == CS_N_FRAMES && g_input->dims->data[2] == CS_N_MELS &&
      g_input->dims->data[3] == 1 && g_output->bytes == 1 &&
      std::fabs(g_input->params.scale - CS_INPUT_SCALE) < 1e-7f &&
      g_input->params.zero_point == CS_INPUT_ZERO_POINT &&
      std::fabs(g_output->params.scale - CS_OUTPUT_SCALE) < 1e-7f &&
      g_output->params.zero_point == CS_OUTPUT_ZERO_POINT;
  if (!ok) {
    Serial.println("ML_INIT_ERROR model shape/quantization differs from feature_config.h");
    g_interpreter = nullptr;
    return false;
  }
  return true;
}

std::int8_t* ChainsawModel::input() { return g_input ? g_input->data.int8 : nullptr; }
float ChainsawModel::inputScale() const { return g_input ? g_input->params.scale : 0; }
int ChainsawModel::inputZeroPoint() const { return g_input ? g_input->params.zero_point : 0; }
unsigned ChainsawModel::arenaUsed() const {
  return g_interpreter ? unsigned(g_interpreter->arena_used_bytes()) : 0;
}

float ChainsawModel::invoke() {
  if (!g_interpreter || g_interpreter->Invoke() != kTfLiteOk) return -1;
  const float p = (int(g_output->data.int8[0]) - g_output->params.zero_point) *
                  g_output->params.scale;
  return (std::isfinite(p) && p >= 0 && p <= 1) ? p : -1;
}
#endif

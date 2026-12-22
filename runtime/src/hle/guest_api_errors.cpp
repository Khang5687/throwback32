// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The Android calls newer than the ones the container implements.
//
// A library that imports one of them has to load, as it does on the phone
// (tools/gen_platform_shims.py --newer, and the shims of the libraries no
// implementation stands behind: NNAPI, NDK binder, MIDI, OpenMAX AL). Only a
// strong import gets there (src/kernel/refused_imports.cpp); dlsym, dlopen and
// weak imports find nothing, as before. The call
// itself then answers with the error, null or empty result its documentation
// gives for a feature the device does not have, and the first call of each name
// is logged. A handler registered later under the same name replaces the row.

#include "armbat/guest_newer_api.h"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "armbat/a32_machine.h"
#include "armbat/hle.h"
#include "armbat/log.h"

namespace armbat {
namespace {

enum class Answer { kNothing, kNull, kFalse, kValue, kLong };

struct Group {
    Answer answer;
    std::int64_t value;
    const char* names;  // separated by spaces
};

constexpr Group kGroups[] = {
    // no result
    {Answer::kNothing, 0,
     "AAudioStreamBuilder_setAllowedCapturePolicy AAudioStreamBuilder_setAttributionTag "
     "AAudioStreamBuilder_setChannelMask AAudioStreamBuilder_setIsContentSpatialized "
     "AAudioStreamBuilder_setPackageName AAudioStreamBuilder_setPrivacySensitive "
     "AAudioStreamBuilder_setSpatializationBehavior AConfiguration_setGrammaticalGender "
     "AFontMatcher_destroy AFontMatcher_setFamilyVariant AFontMatcher_setLocales "
     "AFontMatcher_setStyle AIBinder_Class_disableInterfaceTokenHeader "
     "AIBinder_Class_setOnDump AIBinder_DeathRecipient_delete "
     "AIBinder_DeathRecipient_setOnUnlinked AIBinder_Weak_delete AIBinder_decStrong "
     "AIBinder_incStrong AImageDecoderFrameInfo_delete AImageDecoder_delete "
     "AImageDecoder_setInternallyHandleDisposePrevious AInputEvent_release "
     "AInputReceiverCallbacks_release AInputReceiverCallbacks_setKeyEventCallback "
     "AInputReceiverCallbacks_setMotionEventCallback AInputReceiver_release "
     "AInputTransferToken_release AMediaCodec_releaseName AMediaDataSource_close "
     "AMediaDataSource_setGetAvailableSize AMediaFormat_clear AMediaFormat_setDouble "
     "AMediaFormat_setRect AMediaFormat_setSize AMidiInputPort_close AMidiOutputPort_close "
     "ANeuralNetworksBurst_free ANeuralNetworksCompilation_free ANeuralNetworksEvent_free "
     "ANeuralNetworksExecution_free ANeuralNetworksMemoryDesc_free "
     "ANeuralNetworksMemory_free ANeuralNetworksModel_free AParcel_delete "
     "APersistableBundle_delete APersistableBundle_putBoolean "
     "APersistableBundle_putBooleanVector APersistableBundle_putDouble "
     "APersistableBundle_putDoubleVector APersistableBundle_putInt "
     "APersistableBundle_putIntVector APersistableBundle_putLong "
     "APersistableBundle_putLongVector APersistableBundle_putPersistableBundle "
     "APersistableBundle_putString APersistableBundle_putStringVector "
     "ASensorManager_destroyDirectChannel AStatus_delete AStatus_deleteDescription "
     "ASurfaceControl_acquire ASurfaceControl_release "
     "ASurfaceTransactionStats_getASurfaceControls "
     "ASurfaceTransactionStats_releaseASurfaceControls ASurfaceTransaction_apply "
     "ASurfaceTransaction_clearFrameRate ASurfaceTransaction_delete "
     "ASurfaceTransaction_reparent ASurfaceTransaction_setBuffer "
     "ASurfaceTransaction_setBufferAlpha ASurfaceTransaction_setBufferDataSpace "
     "ASurfaceTransaction_setBufferTransform ASurfaceTransaction_setBufferTransparency "
     "ASurfaceTransaction_setColor ASurfaceTransaction_setCrop "
     "ASurfaceTransaction_setDamageRegion ASurfaceTransaction_setDesiredHdrHeadroom "
     "ASurfaceTransaction_setDesiredPresentTime ASurfaceTransaction_setEnableBackPressure "
     "ASurfaceTransaction_setExtendedRangeBrightness ASurfaceTransaction_setFrameRate "
     "ASurfaceTransaction_setFrameRateWithChangeStrategy "
     "ASurfaceTransaction_setFrameTimeline ASurfaceTransaction_setGeometry "
     "ASurfaceTransaction_setHdrMetadata_cta861_3 "
     "ASurfaceTransaction_setHdrMetadata_smpte2086 ASurfaceTransaction_setOnCommit "
     "ASurfaceTransaction_setOnComplete ASurfaceTransaction_setPosition "
     "ASurfaceTransaction_setScale ASurfaceTransaction_setVisibility "
     "ASurfaceTransaction_setZOrder "
     "AWorkDuration_release AWorkDuration_setActualCpuDurationNanos "
     "AWorkDuration_setActualGpuDurationNanos AWorkDuration_setActualTotalDurationNanos "
     "AWorkDuration_setWorkPeriodStartTimestampNanos android_res_cancel"},
    // AAUDIO_ERROR_UNIMPLEMENTED
    {Answer::kValue, -890,
     "AAudioStream_getHardwareChannelCount AAudioStream_getHardwareFormat "
     "AAudioStream_getHardwareSampleRate AAudioStream_release"},
    // false
    {Answer::kFalse, 0,
     "AAudioStream_isContentSpatialized AAudioStream_isPrivacySensitive "
     "ACameraMetadata_isLogicalMultiCamera AFont_isItalic AIBinder_Weak_lt "
     "AIBinder_associateClass AIBinder_isAlive AIBinder_isHandlingTransaction "
     "AIBinder_isRemote AIBinder_lt AImageDecoderFrameInfo_hasAlphaWithinBounds "
     "AImageDecoder_isAnimated AMediaCodecActionCode_isRecoverable "
     "AMediaCodecActionCode_isTransient AMediaFormat_getDouble AMediaFormat_getRect "
     "APersistableBundle_getBoolean APersistableBundle_getDouble APersistableBundle_getInt "
     "APersistableBundle_getLong APersistableBundle_getPersistableBundle "
     "APersistableBundle_isEqual ASensor_isDirectChannelTypeSupported"},
    // ACAMERA_ERROR_UNSUPPORTED_OPERATION
    {Answer::kValue, -10014,
     "ACameraCaptureSession_captureV2 ACameraCaptureSession_logicalCamera_capture "
     "ACameraCaptureSession_logicalCamera_captureV2 "
     "ACameraCaptureSession_logicalCamera_setRepeatingRequest "
     "ACameraCaptureSession_logicalCamera_setRepeatingRequestV2 "
     "ACameraCaptureSession_prepareWindow ACameraCaptureSession_setRepeatingRequestV2 "
     "ACameraCaptureSession_setWindowPreparedCallback "
     "ACameraCaptureSession_updateSharedOutput "
     "ACameraDevice_createCaptureRequest_withPhysicalIds "
     "ACameraDevice_createCaptureSessionWithSessionParameters "
     "ACameraDevice_isSessionConfigurationSupported "
     "ACameraManager_registerExtendedAvailabilityCallback "
     "ACameraManager_unregisterExtendedAvailabilityCallback ACameraMetadata_getTagFromName "
     "ACaptureRequest_getConstEntry_physicalCamera ACaptureRequest_getUserContext "
     "ACaptureRequest_setEntry_physicalCamera_double "
     "ACaptureRequest_setEntry_physicalCamera_float "
     "ACaptureRequest_setEntry_physicalCamera_i32 "
     "ACaptureRequest_setEntry_physicalCamera_i64 "
     "ACaptureRequest_setEntry_physicalCamera_rational "
     "ACaptureRequest_setEntry_physicalCamera_u8 ACaptureRequest_setUserContext "
     "ACaptureSessionPhysicalOutput_create ACaptureSessionSharedOutput_add "
     "ACaptureSessionSharedOutput_create ACaptureSessionSharedOutput_remove"},
    // no object
    {Answer::kNull, 0,
     "ACameraMetadata_fromCameraMetadata ACaptureRequest_copy AFontMatcher_create "
     "AFontMatcher_match AFont_getLocale AHardwareBuffer_getNativeHandle "
     "AIBinder_Class_define AIBinder_Class_getDescriptor AIBinder_DeathRecipient_new "
     "AIBinder_Weak_clone AIBinder_Weak_new AIBinder_Weak_promote AIBinder_fromJavaBinder "
     "AIBinder_getClass AIBinder_getUserData AIBinder_new AIBinder_toJavaBinder "
     "AImageDecoderFrameInfo_create AImageDecoderHeaderInfo_getMimeType "
     "AImageDecoder_getHeaderInfo AImageDecoder_resultToString AInputEvent_toJava "
     "AInputQueue_fromJava AInputReceiverCallbacks_create "
     "AInputReceiver_createBatchedInputReceiver AInputReceiver_createUnbatchedInputReceiver "
     "AInputReceiver_getInputTransferToken AInputTransferToken_fromJava "
     "AInputTransferToken_toJava AKeyEvent_fromJava AMediaCodec_getBufferFormat "
     "AMediaCodec_getInputFormat AMediaDataSource_newUri AMediaExtractor_getFileFormat "
     "AMediaMuxer_append AMediaMuxer_getTrackFormat AMediaMuxer_new AMotionEvent_fromJava "
     "AParcel_create AParcel_fromJavaParcel APersistableBundle_dup APersistableBundle_new "
     "ASurfaceControl_create ASurfaceControl_createFromWindow ASurfaceControl_fromJava "
     "ASurfaceTransaction_create ASurfaceTransaction_fromJava AWorkDuration_create"},
    // STATUS_INVALID_OPERATION, -ENOSYS
    {Answer::kValue, -38,
     "AHardwareBuffer_readFromParcel AHardwareBuffer_writeToParcel AIBinder_dump "
     "AIBinder_getExtension AIBinder_linkToDeath AIBinder_ping AIBinder_prepareTransaction "
     "AIBinder_setExtension AIBinder_transact AIBinder_unlinkToDeath "
     "ANativeWindow_readFromParcel ANativeWindow_writeToParcel AParcel_appendFrom "
     "AParcel_marshal AParcel_readBool AParcel_readBoolArray AParcel_readByte "
     "AParcel_readByteArray AParcel_readChar AParcel_readCharArray AParcel_readDouble "
     "AParcel_readDoubleArray AParcel_readFloat AParcel_readFloatArray AParcel_readInt32 "
     "AParcel_readInt32Array AParcel_readInt64 AParcel_readInt64Array "
     "AParcel_readParcelFileDescriptor AParcel_readParcelableArray AParcel_readStatusHeader "
     "AParcel_readString AParcel_readStringArray AParcel_readStrongBinder AParcel_readUint32 "
     "AParcel_readUint32Array AParcel_readUint64 AParcel_readUint64Array AParcel_reset "
     "AParcel_setDataPosition AParcel_unmarshal AParcel_writeBool AParcel_writeBoolArray "
     "AParcel_writeByte AParcel_writeByteArray AParcel_writeChar AParcel_writeCharArray "
     "AParcel_writeDouble AParcel_writeDoubleArray AParcel_writeFloat "
     "AParcel_writeFloatArray AParcel_writeInt32 AParcel_writeInt32Array AParcel_writeInt64 "
     "AParcel_writeInt64Array AParcel_writeParcelFileDescriptor AParcel_writeParcelableArray "
     "AParcel_writeStatusHeader AParcel_writeString AParcel_writeStringArray "
     "AParcel_writeStrongBinder AParcel_writeUint32 AParcel_writeUint32Array "
     "AParcel_writeUint64 AParcel_writeUint64Array APersistableBundle_readFromParcel "
     "APersistableBundle_writeToParcel ASensorEventQueue_requestAdditionalInfoEvents "
     "ASensorManager_configureDirectReport ASensorManager_createHardwareBufferDirectChannel "
     "ASensorManager_createSharedMemoryDirectChannel ASensorManager_getDynamicSensorList "
     "android_res_nresult android_res_nsend"},
    // ANDROID_IMAGE_DECODER_INTERNAL_ERROR
    {Answer::kValue, -8,
     "AImageDecoderHeaderInfo_getAlphaFlags AImageDecoder_advanceFrame "
     "AImageDecoder_computeSampledSize AImageDecoder_createFromAAsset "
     "AImageDecoder_createFromBuffer AImageDecoder_createFromFd AImageDecoder_decodeImage "
     "AImageDecoder_getFrameInfo AImageDecoder_rewind AImageDecoder_setAndroidBitmapFormat "
     "AImageDecoder_setCrop AImageDecoder_setDataSpace AImageDecoder_setTargetSize "
     "AImageDecoder_setUnpremultipliedRequired"},
    // AMEDIA_ERROR_UNSUPPORTED
    {Answer::kValue, -10002,
     "AImageReader_acquireLatestImageAsync AImageReader_acquireNextImageAsync "
     "AImageReader_newWithDataSpace AImage_getDataSpace AMediaCodecCryptoInfo_getClearBytes "
     "AMediaCodecCryptoInfo_getEncryptedBytes AMediaCodecCryptoInfo_getIV "
     "AMediaCodecCryptoInfo_getKey AMediaCodec_createInputSurface "
     "AMediaCodec_createPersistentInputSurface AMediaCodec_getName AMediaCodec_releaseCrypto "
     "AMediaCodec_setAsyncNotifyCallback AMediaCodec_setInputSurface "
     "AMediaCodec_setOnFrameRenderedCallback AMediaCodec_setParameters "
     "AMediaCodec_signalEndOfInputStream AMediaExtractor_getSampleFormat AMediaFormat_copy "
     "AMediaMuxer_addTrack AMediaMuxer_delete AMediaMuxer_getTrackCount "
     "AMediaMuxer_setLocation AMediaMuxer_setOrientationHint AMediaMuxer_start "
     "AMediaMuxer_stop AMediaMuxer_writeSampleData AMidiDevice_fromJava "
     "AMidiDevice_getDefaultProtocol AMidiDevice_getNumInputPorts "
     "AMidiDevice_getNumOutputPorts AMidiDevice_getType AMidiDevice_release "
     "AMidiInputPort_open AMidiInputPort_send AMidiInputPort_sendFlush "
     "AMidiInputPort_sendWithTimestamp AMidiOutputPort_open AMidiOutputPort_receive"},
    // ANEURALNETWORKS_OP_FAILED
    {Answer::kValue, 5,
     "ANeuralNetworksBurst_create ANeuralNetworksCompilation_create "
     "ANeuralNetworksCompilation_createForDevices ANeuralNetworksCompilation_finish "
     "ANeuralNetworksCompilation_getPreferredMemoryAlignmentForInput "
     "ANeuralNetworksCompilation_getPreferredMemoryAlignmentForOutput "
     "ANeuralNetworksCompilation_getPreferredMemoryPaddingForInput "
     "ANeuralNetworksCompilation_getPreferredMemoryPaddingForOutput "
     "ANeuralNetworksCompilation_setCaching ANeuralNetworksCompilation_setPreference "
     "ANeuralNetworksCompilation_setPriority ANeuralNetworksCompilation_setTimeout "
     "ANeuralNetworksDevice_getFeatureLevel ANeuralNetworksDevice_getName "
     "ANeuralNetworksDevice_getType ANeuralNetworksDevice_getVersion "
     "ANeuralNetworksDevice_wait ANeuralNetworksEvent_createFromSyncFenceFd "
     "ANeuralNetworksEvent_getSyncFenceFd ANeuralNetworksEvent_wait "
     "ANeuralNetworksExecution_burstCompute ANeuralNetworksExecution_compute "
     "ANeuralNetworksExecution_create ANeuralNetworksExecution_enableInputAndOutputPadding "
     "ANeuralNetworksExecution_getDuration "
     "ANeuralNetworksExecution_getOutputOperandDimensions "
     "ANeuralNetworksExecution_getOutputOperandRank ANeuralNetworksExecution_setInput "
     "ANeuralNetworksExecution_setInputFromMemory ANeuralNetworksExecution_setLoopTimeout "
     "ANeuralNetworksExecution_setMeasureTiming ANeuralNetworksExecution_setOutput "
     "ANeuralNetworksExecution_setOutputFromMemory ANeuralNetworksExecution_setReusable "
     "ANeuralNetworksExecution_setTimeout ANeuralNetworksExecution_startCompute "
     "ANeuralNetworksExecution_startComputeWithDependencies "
     "ANeuralNetworksMemoryDesc_addInputRole ANeuralNetworksMemoryDesc_addOutputRole "
     "ANeuralNetworksMemoryDesc_create ANeuralNetworksMemoryDesc_finish "
     "ANeuralNetworksMemoryDesc_setDimensions ANeuralNetworksMemory_copy "
     "ANeuralNetworksMemory_createFromAHardwareBuffer ANeuralNetworksMemory_createFromDesc "
     "ANeuralNetworksMemory_createFromFd ANeuralNetworksModel_addOperand "
     "ANeuralNetworksModel_addOperation ANeuralNetworksModel_create "
     "ANeuralNetworksModel_finish ANeuralNetworksModel_getSupportedOperationsForDevices "
     "ANeuralNetworksModel_identifyInputsAndOutputs "
     "ANeuralNetworksModel_relaxComputationFloat32toFloat16 "
     "ANeuralNetworksModel_setOperandSymmPerChannelQuantParams "
     "ANeuralNetworksModel_setOperandValue ANeuralNetworksModel_setOperandValueFromMemory "
     "ANeuralNetworksModel_setOperandValueFromModel ANeuralNetworks_getDevice"},
    // AAUDIO_ALLOW_CAPTURE_BY_ALL
    {Answer::kValue, 1,
     "AAudioStream_getAllowedCapturePolicy"},
    // AAUDIO_SPATIALIZATION_BEHAVIOR_NEVER
    {Answer::kValue, 2,
     "AAudioStream_getSpatializationBehavior"},
    // none, unspecified or empty
    {Answer::kValue, 0,
     "AAudioStream_getChannelMask AConfiguration_getGrammaticalGender AFont_getAxisCount "
     "AFont_getAxisTag AFont_getAxisValue AFont_getCollectionIndex AFont_getWeight "
     "AImageDecoderFrameInfo_getBlendOp AImageDecoderFrameInfo_getDisposeOp "
     "AImageDecoderHeaderInfo_getAndroidBitmapFormat AImageDecoderHeaderInfo_getDataSpace "
     "AImageDecoderHeaderInfo_getHeight AImageDecoderHeaderInfo_getWidth "
     "AImageDecoder_getMinimumStride AImageDecoder_getRepeatCount "
     "AMediaCodecCryptoInfo_getMode AMediaCodecCryptoInfo_getNumSubSamples "
     "AParcel_getDataPosition AParcel_getDataSize APersistableBundle_erase "
     "APersistableBundle_size ASensor_getHighestDirectReportRateLevel"},
    // no time
    {Answer::kLong, 0,
     "AImageDecoderFrameInfo_getDuration"},
    // unknown
    {Answer::kLong, -1,
     "AMediaExtractor_getCachedDuration APerformanceHint_getPreferredUpdateRateNanos "
     "ASurfaceTransactionStats_getAcquireTime ASurfaceTransactionStats_getLatchTime"},
    // ANEURALNETWORKS_FEATURE_LEVEL_3, the first with a device list: callers
    // read that list and compute on the CPU when it is empty
    {Answer::kLong, 29,
     "ANeuralNetworks_getRuntimeFeatureLevel"},
    // the documented default, ns
    {Answer::kLong, 2000000000,
     "ANeuralNetworks_getDefaultLoopTimeout"},
    // the documented maximum, ns
    {Answer::kLong, 15000000000,
     "ANeuralNetworks_getMaximumLoopTimeout"},
    // EINVAL
    {Answer::kValue, 22,
     "APerformanceHint_reportActualWorkDuration2 APerformanceHint_setPreferPowerEfficiency "
     "APerformanceHint_setThreads"},
    // ENOSYS
    {Answer::kValue, 38,
     "AThermal_getThermalHeadroomThresholds"},
    // no descriptor, no key, no sample, bad parameter
    {Answer::kValue, -1,
     "AIBinder_debugGetRefCount AMediaExtractor_getSampleSize "
     "APersistableBundle_getBooleanKeys APersistableBundle_getBooleanVector "
     "APersistableBundle_getBooleanVectorKeys APersistableBundle_getDoubleKeys "
     "APersistableBundle_getDoubleVector APersistableBundle_getDoubleVectorKeys "
     "APersistableBundle_getIntKeys APersistableBundle_getIntVector "
     "APersistableBundle_getIntVectorKeys APersistableBundle_getLongKeys "
     "APersistableBundle_getLongVector APersistableBundle_getLongVectorKeys "
     "APersistableBundle_getPersistableBundleKeys APersistableBundle_getString "
     "APersistableBundle_getStringKeys APersistableBundle_getStringVector "
     "APersistableBundle_getStringVectorKeys ASurfaceTransactionStats_getPresentFenceFd "
     "ASurfaceTransactionStats_getPreviousReleaseFenceFd AndroidBitmap_compress "
     "AndroidBitmap_getHardwareBuffer"},
    // XA_RESULT_FEATURE_UNSUPPORTED
    {Answer::kValue, 12,
     "xaCreateEngine xaQueryNumSupportedEngineInterfaces xaQuerySupportedEngineInterfaces"},
};

// Where a call writes the object it makes: the argument's word is cleared, so a
// caller that ignores the error does not use what was there.
constexpr std::pair<std::string_view, int> kObjectArguments[] = {
    {"AHardwareBuffer_readFromParcel", 1},
    {"AIBinder_getExtension", 1},
    {"AIBinder_prepareTransaction", 1},
    {"AIBinder_transact", 3},
    {"AImageDecoder_createFromAAsset", 1},
    {"AImageDecoder_createFromBuffer", 2},
    {"AImageDecoder_createFromFd", 1},
    {"AImageReader_acquireLatestImageAsync", 1},
    {"AImageReader_acquireNextImageAsync", 1},
    {"AImageReader_newWithDataSpace", 7},
    {"AMediaCodec_createInputSurface", 1},
    {"AMediaCodec_createPersistentInputSurface", 0},
    {"AMediaCodec_getName", 1},
    {"AMidiDevice_fromJava", 2},
    {"AMidiInputPort_open", 2},
    {"AMidiOutputPort_open", 2},
    {"ANativeWindow_readFromParcel", 1},
    {"ANeuralNetworksBurst_create", 1},
    {"ANeuralNetworksCompilation_create", 1},
    {"ANeuralNetworksCompilation_createForDevices", 3},
    {"ANeuralNetworksEvent_createFromSyncFenceFd", 1},
    {"ANeuralNetworksExecution_create", 1},
    {"ANeuralNetworksExecution_startCompute", 1},
    {"ANeuralNetworksExecution_startComputeWithDependencies", 6},
    {"ANeuralNetworksMemoryDesc_create", 0},
    {"ANeuralNetworksMemory_createFromAHardwareBuffer", 1},
    {"ANeuralNetworksMemory_createFromDesc", 1},
    {"ANeuralNetworksMemory_createFromFd", 4},
    {"ANeuralNetworksModel_create", 0},
    {"ANeuralNetworks_getDevice", 1},
    {"AParcel_readStatusHeader", 1},
    {"AParcel_readStrongBinder", 1},
    {"AThermal_getThermalHeadroomThresholds", 1},
    {"AndroidBitmap_getHardwareBuffer", 2},
    {"xaCreateEngine", 0},
    {"xaQueryNumSupportedEngineInterfaces", 0},
};

void LogOnce(std::atomic<bool>& logged, const char* name) {
    if (!logged.load(std::memory_order_relaxed) &&
        !logged.exchange(true, std::memory_order_relaxed)) {
        ARMBAT_LOG_WARN("Armbat", "api: %s is not offered to the guest: answers with its error",
                        name);
    }
}

HleFunction Refusal(const std::string& name, Answer answer, std::int64_t value, int object) {
    auto logged = std::make_shared<std::atomic<bool>>(false);
    return [name, answer, value, object, logged](HleCall& call) {
        LogOnce(*logged, name.c_str());
        if (object >= 0) {
            const std::uint32_t target = call.Arg(static_cast<std::size_t>(object));
            const std::uint32_t none = 0;
            if (target != 0) {
                call.CopyOut(target, &none, sizeof(none));
            }
        }
        switch (answer) {
        case Answer::kNothing: break;
        case Answer::kNull:
        case Answer::kFalse: call.Return(0); break;
        case Answer::kValue: call.Return(static_cast<std::uint32_t>(value)); break;
        case Answer::kLong:
            call.ReturnPair(static_cast<std::uint32_t>(value),
                            static_cast<std::uint32_t>(value >> 32));
            break;
        }
    };
}

// NDK binder's status objects carry one bit here: OK, or the failure every
// other binder call of this table reports.
constexpr std::uint32_t kStatusOk = 1;
constexpr std::uint32_t kStatusFailed = 2;
constexpr std::int32_t kStatusInvalidOperation = -ENOSYS;  // STATUS_INVALID_OPERATION
constexpr std::int32_t kTransactionFailed = -129;          // EX_TRANSACTION_FAILED

void RegisterBinderStatus(HleRegistry& registry) {
    registry.Add("AStatus_newOk", [](HleCall& call) { call.Return(kStatusOk); });
    for (const char* name : {"AStatus_fromStatus", "AStatus_fromExceptionCode"}) {
        registry.Add(name, [](HleCall& call) {
            call.Return(call.Arg(0) == 0 ? kStatusOk : kStatusFailed);
        });
    }
    for (const char* name :
         {"AStatus_fromExceptionCodeWithMessage", "AStatus_fromServiceSpecificError",
          "AStatus_fromServiceSpecificErrorWithMessage"}) {
        registry.Add(name, [](HleCall& call) { call.Return(kStatusFailed); });
    }
    registry.Add("AStatus_isOk",
                 [](HleCall& call) { call.Return(call.Arg(0) == kStatusOk ? 1 : 0); });
    registry.Add("AStatus_getStatus", [](HleCall& call) {
        call.Return(call.Arg(0) == kStatusOk
                        ? 0
                        : static_cast<std::uint32_t>(kStatusInvalidOperation));
    });
    registry.Add("AStatus_getExceptionCode", [](HleCall& call) {
        call.Return(call.Arg(0) == kStatusOk ? 0 : static_cast<std::uint32_t>(kTransactionFailed));
    });
    registry.Add("AStatus_getServiceSpecificError", [](HleCall& call) { call.Return(0); });
    registry.Add("AStatus_getMessage", [](HleCall& call) {
        call.Return(0);  // no message, as for a status made without one
    });
    registry.Add("AStatus_getDescription", [&registry](HleCall& call) {
        static const std::uint32_t text = [&call, &registry] {
            constexpr char kText[] = "Status(-129, EX_TRANSACTION_FAILED): no binder";
            const std::uint32_t address = registry.AllocateData(sizeof(kText));
            if (address != 0) {
                call.CopyOut(address, kText, sizeof(kText));
            }
            return address;
        }();
        call.Return(text);
    });
}

// Opaque binary blobs (API 9): no blob is ever mounted, and a caller that asks
// for one hears so through its callback, as for a file the system refuses.
void RegisterObbStorage(HleRegistry& registry) {
    constexpr std::uint32_t kManager = 1;
    registry.Add("AObbScanner_getObbInfo", Refusal("AObbScanner_getObbInfo", Answer::kNull, 0, -1));
    for (const char* name : {"AObbInfo_getPackageName", "AObbInfo_getVersion", "AObbInfo_getFlags",
                             "AStorageManager_isObbMounted", "AStorageManager_getMountedObbPath"}) {
        registry.Add(name, [](HleCall& call) { call.Return(0); });
    }
    registry.Add("AObbInfo_delete", [](HleCall&) {});
    registry.Add("AStorageManager_new", [](HleCall& call) { call.Return(kManager); });
    registry.Add("AStorageManager_delete", [](HleCall&) {});
    // (manager, file, key or force, callback, data)
    const auto refuse = [&registry](const char* name, std::uint32_t state) {
        auto logged = std::make_shared<std::atomic<bool>>(false);
        registry.Add(name, [name, state, logged](HleCall& call) {
            LogOnce(*logged, name);
            if (call.Arg(3) != 0) {
                call.Machine().CallNested(call.Arg(3), {call.Arg(1), state, call.Arg(4)});
            }
        });
    };
    refuse("AStorageManager_mountObb", 21);    // AOBB_STATE_ERROR_COULD_NOT_MOUNT
    refuse("AStorageManager_unmountObb", 23);  // AOBB_STATE_ERROR_NOT_MOUNTED
}

}  // namespace

void RegisterApiErrors(HleRegistry& registry) {
    std::unordered_map<std::string_view, int> objects(std::begin(kObjectArguments),
                                                      std::end(kObjectArguments));
    for (const Group& group : kGroups) {
        std::string_view names = group.names;
        while (!names.empty()) {
            const std::size_t end = names.find(' ');
            const std::string_view name = names.substr(0, end);
            const auto object = objects.find(name);
            registry.Add(std::string(name),
                         Refusal(std::string(name), group.answer, group.value,
                                 object != objects.end() ? object->second : -1));
            names.remove_prefix(end == std::string_view::npos ? names.size() : end + 1);
        }
    }
    // An ARect comes back through a hidden first argument.
    registry.Add("AImageDecoderFrameInfo_getFrameRect", [](HleCall& call) {
        const std::int32_t empty[4] = {};
        call.CopyOut(call.Arg(0), empty, sizeof(empty));
    });
    // No NNAPI device: the caller computes on the CPU.
    registry.Add("ANeuralNetworks_getDeviceCount", [](HleCall& call) {
        const std::uint32_t none = 0;
        call.CopyOut(call.Arg(0), &none, sizeof(none));
        call.Return(0);
    });
    RegisterBinderStatus(registry);
    RegisterObbStorage(registry);
}

}  // namespace armbat

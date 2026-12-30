// License: https://github.com/CrendKing/avisynth_filter/blob/master/LICENSE.txt

#include "frame_handler.h"

#include "constants.h"
#include "filter.h"
#ifdef FRELIO_OBSERVER
#include "observer.h"
#endif
#include "Terminal.h"


namespace SynthFilter {

static void SetDuration(VSFrame *frame, REFERENCE_TIME ticks) {
    REFERENCE_TIME den = UNITS;
    CoprimeIntegers(ticks, den);
    auto *props = AVSF_VPS_API->getFramePropertiesRW(frame);
    AVSF_VPS_API->mapSetInt(props, FRAME_PROP_NAME_DURATION_NUM, ticks, maReplace);
    AVSF_VPS_API->mapSetInt(props, FRAME_PROP_NAME_DURATION_DEN, den, maReplace);
}

auto FrameHandler::AddInputSample(IMediaSample *inputSample) -> HRESULT {
    HRESULT hr;

    _addInputSampleCv.wait(_filter.m_csReceive, [this]() -> bool {
        if (_isFlushing || _outputFailed) {
            return true;
        }

        if (_nextSourceFrameNb <= Environment::GetInstance().GetInitialSrcBuffer()) {
            return true;
        }

        UpdateExtraSrcBuffer();

        // at least NUM_SRC_FRAMES_PER_PROCESSING source frames are needed in queue for stop time calculation
        if (GetInputBufferSize() < NUM_SRC_FRAMES_PER_PROCESSING + _extraSrcBuffer) {
            return true;
        }

        return _nextSourceFrameNb <= static_cast<int64_t>(_lastUsedSourceFrameNb.load()) + Environment::GetInstance().GetInitialSrcBuffer()
                                     + NUM_SRC_FRAMES_PER_PROCESSING + MainFrameServer::GetInstance().GetSourceRadius();
    });

    if (_outputFailed && !_isFlushing) return E_FAIL;
    if (_isFlushing || _isStopping) {
        Environment::GetInstance().Log(L"Reject input sample due to flush or stop");
        return S_FALSE;
    }

    if ((_filter._isInputMediaTypeChanged || _filter._needReloadScript) && !ChangeOutputFormat()) {
        return S_FALSE;
    }

    REFERENCE_TIME inputSampleStartTime;
    REFERENCE_TIME inputSampleStopTime = 0;
    const HRESULT timeStatus = inputSample->GetTime(&inputSampleStartTime, &inputSampleStopTime);
    if (FAILED(timeStatus)) {
        // The main script has not loaded yet during prebuffering.
        const auto &info = _filter._inputVideoFormat.videoInfo;
        inputSampleStartTime = llMulDiv(_nextSourceFrameNb, info.fpsDen * UNITS, info.fpsNum, 0);
    }

    {
        const std::shared_lock sharedSourceLock(_sourceMutex);

        // since the key of _sourceFrames is frame number, which only strictly increases, rbegin() returns the last emplaced frame
        if (const REFERENCE_TIME lastSampleStartTime = _sourceFrames.empty() ? -1 : _sourceFrames.rbegin()->second.startTime;
            inputSampleStartTime <= lastSampleStartTime) {
            Environment::GetInstance().Log(L"Reject input sample due to start time going backward: curr %10lld last %10lld", inputSampleStartTime, lastSampleStartTime);
            return S_FALSE;
        }
    }

    RefreshInputFrameRates(_nextSourceFrameNb);

    BYTE *sampleBuffer;
    hr = inputSample->GetPointer(&sampleBuffer);
    if (FAILED(hr)) {
        return S_FALSE;
    }

    const auto &input = _filter._inputVideoFormat;
    if (input.pixelFormat->subsampleWidthRatio == 2 && input.pixelFormat->subsampleHeightRatio == 2) {
        const auto &vi = input.videoInfo;
        // DIB sizes can contain extra bytes after the last row. Plane offsets
        // use the negotiated pitch, never the buffer length divided by height.
        const int64_t rows = int64_t(vi.height) + vi.height / 2;
        const int64_t pitch = int64_t(input.bmi.biWidth) * vi.format.bytesPerSample;
        if (vi.width <= 0 || vi.height <= 0 || input.bmi.biWidth < vi.width ||
            ((vi.width | vi.height | input.bmi.biWidth) & 1) ||
            pitch > std::min(inputSample->GetActualDataLength(), inputSample->GetSize()) / rows) {
            Environment::GetInstance().Log(L"Invalid 4:2:0 input layout or short sample");
            return E_FAIL;
        }
    }
#ifdef FRELIO_OBSERVER
    if (!_nextSourceFrameNb) probeSample(inputSample, L"input");
    const auto beforeConvert = probeMicros();
#endif
    VSFrame *frame = Format::CreateFrame(input, sampleBuffer);
#ifdef FRELIO_OBSERVER
    Environment::GetInstance().Log(L"BENCH input %d %lld", _nextSourceFrameNb, probeMicros() - beforeConvert);
#endif
    VSMap *frameProps = AVSF_VPS_API->getFramePropertiesRW(frame);

    AVSF_VPS_API->mapSetFloat(frameProps, FRAME_PROP_NAME_ABS_TIME, inputSampleStartTime / static_cast<double>(UNITS), maReplace);
    AVSF_VPS_API->mapSetInt(frameProps, "_SARNum", _filter._inputVideoFormat.pixelAspectRatioNum, maReplace);
    AVSF_VPS_API->mapSetInt(frameProps, "_SARDen", _filter._inputVideoFormat.pixelAspectRatioDen, maReplace);
    AVSF_VPS_API->mapSetInt(frameProps, FRAME_PROP_NAME_SOURCE_FRAME_NB, _nextSourceFrameNb, maReplace);

    if (const std::optional<int> &optColorRange = _filter._inputVideoFormat.colorSpaceInfo.colorRange) {
        AVSF_VPS_API->mapSetInt(frameProps, "_ColorRange", *optColorRange, maReplace);
    }
    AVSF_VPS_API->mapSetInt(frameProps, "_Primaries", _filter._inputVideoFormat.colorSpaceInfo.primaries, maReplace);
    AVSF_VPS_API->mapSetInt(frameProps, "_Matrix", _filter._inputVideoFormat.colorSpaceInfo.matrix, maReplace);
    AVSF_VPS_API->mapSetInt(frameProps, "_Transfer", _filter._inputVideoFormat.colorSpaceInfo.transfer, maReplace);

    const DWORD typeSpecificFlags = _filter.m_pInput->SampleProps()->dwTypeSpecificFlags;
    const int rfpFieldBased = [&]() {
        if (typeSpecificFlags & AM_VIDEO_FLAG_WEAVE) {
            return VSFieldBased::VSC_FIELD_PROGRESSIVE;
        } else if (typeSpecificFlags & AM_VIDEO_FLAG_FIELD1FIRST) {
            return VSFieldBased::VSC_FIELD_TOP;
        } else {
            return VSFieldBased::VSC_FIELD_BOTTOM;
        }
    }();
    AVSF_VPS_API->mapSetInt(frameProps, FRAME_PROP_NAME_FIELD_BASED, rfpFieldBased, maReplace);
    AVSF_VPS_API->mapSetInt(frameProps, FRAME_PROP_NAME_TYPE_SPECIFIC_FLAGS, typeSpecificFlags, maReplace);

    std::unique_ptr<HDRSideData> hdrSideData = std::make_unique<HDRSideData>();
    {
        if (const ATL::CComQIPtr<IMediaSideData> inputSampleSideData(inputSample); inputSampleSideData != nullptr) {
            hdrSideData->ReadFrom(inputSampleSideData);

            if (const std::optional<const BYTE *> optHdr = hdrSideData->GetHDRData()) {
                _filter._inputVideoFormat.hdrType = 1;

                if (const std::optional<const BYTE *> optHdrCll = hdrSideData->GetHDRContentLightLevelData()) {
                    _filter._inputVideoFormat.hdrLuminance = reinterpret_cast<const MediaSideDataHDRContentLightLevel *>(*optHdrCll)->MaxCLL;
                } else {
                    _filter._inputVideoFormat.hdrLuminance = static_cast<int>(reinterpret_cast<const MediaSideDataHDR *>(*optHdr)->max_display_mastering_luminance);
                }
            }
        }
    }

    {
        const std::unique_lock uniqueSourceLock(_sourceMutex);

        // The next start time is more reliable than the decoder's estimated stop.
        // Publish both duration properties before readers can see this pair.
        if (!_sourceFrames.empty()) {
            auto &previous = _sourceFrames.rbegin()->second;
            SetDuration(previous.autoFrame.frame, inputSampleStartTime - previous.startTime);
        }
        _sourceFrames.emplace(std::piecewise_construct,
                              std::forward_as_tuple(_nextSourceFrameNb),
                              std::forward_as_tuple(frame, inputSampleStartTime, std::move(hdrSideData)));
        Environment::GetInstance().Log(L"Store source frame: %6d at %10lld ~ %10lld duration(literal) %10lld, last_used %6d, extra_buffer %6d",
                                       _nextSourceFrameNb,
                                       inputSampleStartTime,
                                       inputSampleStopTime,
                                       inputSampleStopTime - inputSampleStartTime,
                                       _lastUsedSourceFrameNb.load(),
                                       _extraSrcBuffer);

        _lastSampleDuration = timeStatus == S_OK ? inputSampleStopTime - inputSampleStartTime : 0;
        _nextSourceFrameNb += 1;
    }
    _newSourceFrameCv.notify_all();

    // delay activating the main frameserver until we have enough pre-buffered frames in store
    if (_nextSourceFrameNb < Environment::GetInstance().GetInitialSrcBuffer()) {
        return S_OK;
    } else if (_nextSourceFrameNb == Environment::GetInstance().GetInitialSrcBuffer()) {
        MainFrameServer::GetInstance().ReloadScript(_filter.m_pInput->CurrentMediaType(), true);
    }

    return QueueOutputThrough(OutputPosition(_nextSourceFrameNb - 2, false));
}

// Use the exact script rate. Rounding its period to 100 ns before multiplying
// can enqueue extra frames near the end of long, high-rate videos.
auto FrameHandler::OutputPosition(int sourceCount, bool roundNearest) const -> int {
    auto &server = MainFrameServer::GetInstance();
    const auto *out = AVSF_VPS_API->getVideoInfo(server.GetScriptClip());
    const auto ticks = sourceCount * server.GetSourceAvgFrameDuration();
    const auto den = out->fpsDen * UNITS;
    return static_cast<int>(llMulDiv(ticks, out->fpsNum, den, roundNearest ? den / 2 : 0));
}

auto FrameHandler::QueueOutputThrough(int last) -> HRESULT {
    while (_nextOutputFrameNb <= last) {
        // before every async request to a frame, we need to keep track of the request so that when flushing we can wait for
        // any pending request to finish before destroying the script

        int outputFrameNb;
        {
            const std::unique_lock uniqueOutputLock(_outputMutex);

            if (_isFlushing) {
                return S_FALSE;
            }
            outputFrameNb = _nextOutputFrameNb++;
            _outputFrames.emplace(outputFrameNb, nullptr);
            ++_pendingOutputFrames;
        }
        AVSF_VPS_API->getFrameAsync(outputFrameNb, MainFrameServer::GetInstance().GetScriptClip(), VpsGetFrameCallback, this);
    }

    return S_OK;
}

auto FrameHandler::GetSourceFrame(int frameNb) -> const VSFrame * {
    std::shared_lock sharedSourceLock(_sourceMutex);
    Environment::GetInstance().Log(L"Wait for source frame: frameNb %6d input queue size %2zd", frameNb, _sourceFrames.size());

    decltype(_sourceFrames)::const_iterator iter;
    _newSourceFrameCv.wait(sharedSourceLock, [this, &iter, frameNb]() -> bool {
        if (_isFlushing) {
            return true;
        }

        // use map.lower_bound() in case the exact frame is removed by the script
        iter = _sourceFrames.lower_bound(frameNb);
        if (iter == _sourceFrames.end()) {
            if (!_sourceEnded || _sourceFrames.empty()) return false;
            iter = std::prev(_sourceFrames.end());
        }

        const VSMap *frameProps = AVSF_VPS_API->getFramePropertiesRO(iter->second.autoFrame.frame);
        return AVSF_VPS_API->mapNumElements(frameProps, FRAME_PROP_NAME_DURATION_NUM) > 0 && AVSF_VPS_API->mapNumElements(frameProps, FRAME_PROP_NAME_DURATION_DEN) > 0;
    });

    if (_isFlushing) {
        Environment::GetInstance().Log(L"Drain for frame %6d", frameNb);
        return FrameServerCommon::GetInstance().CreateSourceDummyFrame(MainFrameServer::GetInstance().GetVsCore());
    }

    Environment::GetInstance().Log(L"Return source frame %6d", frameNb);
    return AVSF_VPS_API->addFrameRef(iter->second.autoFrame.frame);
}

auto FrameHandler::BeginFlush() -> void {
    Environment::GetInstance().Log(L"FrameHandler start BeginFlush()");

    // make sure there is at most one flush session active at any time
    // or else assumptions such as "_isFlushing stays true until end of EndFlush()" will no longer hold

    _isFlushing.wait(true);
    {
        const std::scoped_lock flushLocks(_sourceMutex, _outputMutex);
        _isFlushing = true;
    }

    _addInputSampleCv.notify_all();
    _newSourceFrameCv.notify_all();
    _deliverSampleCv.notify_all();

    Environment::GetInstance().Log(L"FrameHandler finish BeginFlush()");
}

auto FrameHandler::WaitForPendingOutputFrames() -> void {
    std::unique_lock outputLock(_outputMutex);
    Environment::GetInstance().Log(L"Wait for pending VapourSynth callbacks: %zu", _pendingOutputFrames);
    _flushOutputSampleCv.wait(outputLock, [this]() { return _pendingOutputFrames == 0; });
    Environment::GetInstance().Log(L"VapourSynth callbacks drained");
}

auto FrameHandler::EndFlush() -> void {
    Environment::GetInstance().Log(L"FrameHandler start EndFlush()");
    WaitForPendingOutputFrames();
    {
        const std::unique_lock outputLock(_outputMutex);
        for (const auto &[id, pending] : _outputFrames) Terminal::release(pending.frame);
        _outputFrames.clear();
    }

    ResetInput();

    _isFlushing = false;
    _isFlushing.notify_all();

    Environment::GetInstance().Log(L"FrameHandler finish EndFlush()");
}

auto VS_CC FrameHandler::VpsGetFrameCallback(void *userData, const VSFrame *f, int n, VSNode *node, const char *errorMsg) -> void {
    if (f == nullptr) {
        Environment::GetInstance().Log(L"Fail to generate output frame %6d with message: %hs", n, errorMsg);
    }

    FrameHandler *frameHandler = static_cast<FrameHandler *>(userData);
    std::unique_lock outputLock(frameHandler->_outputMutex);
    Environment::GetInstance().Log(L"Output frame %6d is ready, output queue size %2zd", n, frameHandler->_outputFrames.size());

    bool notifyFailure = false;
    if (frameHandler->_isFlushing) {
        frameHandler->_outputFrames.erase(n);
        Terminal::release(f);
        if (f) AVSF_VPS_API->freeFrame(f);
    } else {
        if (!f) {
            const auto prevFrameIter = frameHandler->_outputFrames.find(n - 1);
            if (!MainFrameServer::GetInstance().PackedDepth() && prevFrameIter != frameHandler->_outputFrames.end() && prevFrameIter->second.frame) {
                f = AVSF_VPS_API->addFrameRef(prevFrameIter->second.frame);
                Environment::GetInstance().Log(L"Fallback by reusing the previous frame");
            }
            // A missing output can never become ready after its callback returns.
            // Temporal inference also needs an unbroken history, even when a fallback exists.
            notifyFailure = (!f || MainFrameServer::GetInstance().GetSourceRadius()) &&
                            !frameHandler->_outputFailed.exchange(true);
        }
        if (f) {
            frameHandler->_outputFrames[n] = const_cast<VSFrame *>(f);
            frameHandler->_deliverSampleCv.notify_all();
        }
    }

    if (notifyFailure) {
        // A flush waits for this callback. Keep it pending while notifying outside the queue lock.
        outputLock.unlock();
        frameHandler->_addInputSampleCv.notify_all();
        frameHandler->_filter.NotifyEvent(EC_ERRORABORT, E_FAIL, 0);
        outputLock.lock();
    }
    --frameHandler->_pendingOutputFrames;
    frameHandler->_flushOutputSampleCv.notify_all();
}

auto FrameHandler::FinishStream() -> bool {
    auto &server = MainFrameServer::GetInstance();
    if (!_nextSourceFrameNb || _outputFailed) return false;
    // A short clip may reach EOS before the normal prebuffer threshold.
    if (!server.GetScriptClip() && !server.ReloadScript(_filter.m_pInput->CurrentMediaType(), true))
        return false;

    REFERENCE_TIME stop;
    {
        const std::unique_lock lock(_sourceMutex);
        if (_isFlushing || _sourceEnded || _sourceFrames.empty()) return true;
        auto &last = _sourceFrames.rbegin()->second;
        const auto duration = _lastSampleDuration > 0 ? _lastSampleDuration : server.GetSourceAvgFrameDuration();
        SetDuration(last.autoFrame.frame, duration);
        stop = last.startTime + duration;
        _sourceEnded = true;
    }
    _newSourceFrameCv.notify_all();
    const int lastOutput = std::max(1, OutputPosition(_nextSourceFrameNb, true)) - 1;
    {
        const std::unique_lock lock(_outputMutex);
        _lastOutputFrameNb = lastOutput;
        _streamStopTime = stop;
    }
    if (QueueOutputThrough(lastOutput) != S_OK) return true;
    {
        const std::unique_lock lock(_outputMutex);
        if (_isFlushing) return true;
        if (!_outputFrames.empty()) {
            _sendEosWhenEmpty = true;
            return true;
        }
    }
    _filter.m_pOutput->DeliverEndOfStream();
    return true;
}

auto FrameHandler::ResetInput() -> void {
    _sourceFrames.clear();

    _lastSampleDuration = 0;
    _outputFailed = false;
    _sourceEnded = false;
    _sendEosWhenEmpty = false;
    _nextSourceFrameNb = 0;
    _lastOutputFrameNb = -1;
    _streamStopTime = 0;
    _nextOutputFrameNb = 0;
    _lastUsedSourceFrameNb = 0;
    _notifyChangedOutputMediaType = false;

    _frameRateCheckpointInputSampleNb = 0;
    _currentInputFrameRate = 0;
}

auto FrameHandler::PrepareOutputSample(ATL::CComPtr<IMediaSample> &outSample, int outputFrameNb, const VSFrame *outputFrame, int sourceFrameNb, REFERENCE_TIME finalStop) -> bool {
    const VSMap *frameProps = AVSF_VPS_API->getFramePropertiesRO(outputFrame);
    int propGetError = peSuccess;
    const int64_t frameDurationNum = AVSF_VPS_API->mapGetInt(frameProps, FRAME_PROP_NAME_DURATION_NUM, 0, &propGetError);
    const int64_t frameDurationDen = AVSF_VPS_API->mapGetInt(frameProps, FRAME_PROP_NAME_DURATION_DEN, 0, &propGetError);
    int64_t frameDuration;

    if (frameDurationNum > 0 && frameDurationDen > 0) {
        frameDuration = llMulDiv(frameDurationNum, UNITS, frameDurationDen, 0);
    } else {
        frameDuration = MainFrameServer::GetInstance().GetScriptAvgFrameDuration();
    }

    if (_nextOutputFrameStartTime == 0) {
        _nextOutputFrameStartTime = static_cast<REFERENCE_TIME>(AVSF_VPS_API->mapGetFloat(frameProps, FRAME_PROP_NAME_ABS_TIME, 0, &propGetError) * UNITS);
    }

    REFERENCE_TIME frameStartTime = _nextOutputFrameStartTime;
    REFERENCE_TIME frameStopTime = frameStartTime + frameDuration;
    // For fractional ratios the final output slot may be shorter or longer.
    if (finalStop > frameStartTime) frameStopTime = finalStop;
    _nextOutputFrameStartTime = frameStopTime;

    Environment::GetInstance().Log(L"Output frame: frameNb %6d startTime %10lld stopTime %10lld duration %10lld", outputFrameNb, frameStartTime, frameStopTime, frameStopTime - frameStartTime);

    if (FAILED(_filter.m_pOutput->GetDeliveryBuffer(&outSample, &frameStartTime, &frameStopTime, 0))) {
        // avoid releasing the invalid pointer in case the function change it to some random invalid address
        outSample.Detach();
        return false;
    }

    AM_MEDIA_TYPE *pmtOut;
    outSample->GetMediaType(&pmtOut);

    if (const std::shared_ptr<AM_MEDIA_TYPE> pmtOutPtr(pmtOut, &DeleteMediaType);
        pmtOut != nullptr && pmtOut->pbFormat != nullptr) {
        _filter.m_pOutput->SetMediaType(static_cast<CMediaType *>(pmtOut));
        _filter._outputVideoFormat = Format::GetVideoFormat(*pmtOut, &MainFrameServer::GetInstance());
        _notifyChangedOutputMediaType = true;
    }

    // The script can change between negotiation and playback (e.g. a model
    // was removed). Do not copy a different layout into the negotiated buffer.
    if (_outputFailed) return false;
    const int packed = MainFrameServer::GetInstance().PackedDepth();
    if (packed || outputFrameNb == 0 || _notifyChangedOutputMediaType) {
        const auto &expected = _filter._outputVideoFormat;
        const auto width = AVSF_VPS_API->getFrameWidth(outputFrame, 0);
        const auto rows = AVSF_VPS_API->getFrameHeight(outputFrame, 0);
        const int height = packed ? rows / 3 * 2 : rows;
        const auto *actual = AVSF_VPS_API->getVideoFrameFormat(outputFrame);
        const int bytes = packed == 10 ? 2 : 1;
        const bool compatible = packed
            ? actual->colorFamily == cfGray && actual->sampleType == stInteger && actual->bitsPerSample == bytes * 8
              && rows > 0 && rows % 3 == 0 && width > 0 && width % 2 == 0
              && height == std::abs(expected.bmi.biHeight) && expected.pixelFormat
              && expected.pixelFormat->mediaSubtype == (packed == 10 ? MEDIASUBTYPE_P010 : MEDIASUBTYPE_NV12)
              && int64_t(expected.bmi.biWidth) * bytes * rows <= outSample->GetSize()
            : vsh::isSameVideoFormat(&expected.videoInfo.format, actual);
        if (!compatible ||
            width > expected.bmi.biWidth || height > std::abs(expected.bmi.biHeight) ||
            (expected.videoInfo.width && width != expected.videoInfo.width) ||
            (expected.videoInfo.height && height != expected.videoInfo.height) ||
            outSample->GetSize() < static_cast<LONGLONG>(expected.bmi.biSizeImage)) {
            Environment::GetInstance().Log(L"Script output does not match the negotiated video format");
            if (!_outputFailed.exchange(true)) {
                _addInputSampleCv.notify_all();
                _filter.NotifyEvent(EC_ERRORABORT, VFW_E_TYPE_NOT_ACCEPTED, 0);
            }
            return false;
        }
    }

    if (_notifyChangedOutputMediaType) {
        outSample->SetMediaType(&_filter.m_pOutput->CurrentMediaType());
        _notifyChangedOutputMediaType = false;

        Environment::GetInstance().Log(L"New output format: name %ls, width %5ld, height %5ld",
                                       _filter._outputVideoFormat.pixelFormat->name,
                                       _filter._outputVideoFormat.bmi.biWidth,
                                       _filter._outputVideoFormat.bmi.biHeight);
    }

    if (FAILED(outSample->SetTime(&frameStartTime, &frameStopTime))) {
        return false;
    }

    if (outputFrameNb == 0 && FAILED(outSample->SetDiscontinuity(TRUE))) {
        return false;
    }

    BYTE *outputBuffer;
    if (FAILED(outSample->GetPointer(&outputBuffer))) {
        return false;
    }

    if ((_filter._outputVideoFormat.outputBufferTemporalFlags & 0b11) == 0b01) {
        MEMORY_BASIC_INFORMATION dstBufferInfo;
        VirtualQuery(outputBuffer, &dstBufferInfo, sizeof(dstBufferInfo));
        _filter._outputVideoFormat.outputBufferTemporalFlags |= (((dstBufferInfo.Protect & PAGE_WRITECOMBINE) != 0) << 2) + 0b10;
    }

    if (const ATL::CComQIPtr<IMediaSample2> outSample2(outSample); outSample2 != nullptr) {
        if (AM_SAMPLE2_PROPERTIES sampleProps; SUCCEEDED(outSample2->GetProperties(SAMPLE2_TYPE_SPECIFIC_FLAGS_SIZE, reinterpret_cast<BYTE *>(&sampleProps)))) {
            if (const int64_t rfpFieldBased = AVSF_VPS_API->mapGetInt(frameProps, FRAME_PROP_NAME_FIELD_BASED, 0, &propGetError);
                propGetError == peUnset || rfpFieldBased == 0) {
                sampleProps.dwTypeSpecificFlags = AM_VIDEO_FLAG_WEAVE;
            } else if (rfpFieldBased == 2) {
                sampleProps.dwTypeSpecificFlags = AM_VIDEO_FLAG_FIELD1FIRST;
            } else {
                sampleProps.dwTypeSpecificFlags = 0;
            }

            if (const int64_t sourceTypeSpecificFlags = AVSF_VPS_API->mapGetInt(frameProps, FRAME_PROP_NAME_TYPE_SPECIFIC_FLAGS, 0, &propGetError);
                sourceTypeSpecificFlags & AM_VIDEO_FLAG_REPEAT_FIELD) {
                sampleProps.dwTypeSpecificFlags |= AM_VIDEO_FLAG_REPEAT_FIELD;
            }

            outSample2->SetProperties(SAMPLE2_TYPE_SPECIFIC_FLAGS_SIZE, reinterpret_cast<BYTE *>(&sampleProps));
        }
    }

#ifdef FRELIO_OBSERVER
    if (!outputFrameNb) probeSample(outSample, L"output");
    const auto beforeConvert = probeMicros();
#endif
    if (packed) {
        const int pitch = _filter._outputVideoFormat.bmi.biWidth * (packed == 10 ? 2 : 1);
        if (!Terminal::write(outputFrame, outSample, _filter.TerminalPin(), outputFrameNb, packed, outputBuffer, pitch)) {
            Environment::GetInstance().Log(L"Frelio GPU output transfer failed for frame %d", outputFrameNb);
            if (!_outputFailed.exchange(true)) {
                _addInputSampleCv.notify_all();
                _filter.NotifyEvent(EC_ERRORABORT, E_FAIL, 0);
            }
            return false;
        }
    } else {
        Format::WriteSample(_filter._outputVideoFormat, outputFrame, outputBuffer);
    }

#ifdef FRELIO_OBSERVER
    Environment::GetInstance().Log(L"BENCH output %d %lld", outputFrameNb, probeMicros() - beforeConvert);
#endif
    if (const ATL::CComQIPtr<IMediaSideData> sideData(outSample); sideData != nullptr) {
        const std::shared_lock lock(_sourceMutex);
        if (const auto source = _sourceFrames.find(sourceFrameNb); source != _sourceFrames.end())
            source->second.hdrSideData->WriteTo(sideData);
    }

    RefreshOutputFrameRates(outputFrameNb);

    return true;
}

auto FrameHandler::WorkerProc() -> void {
    const auto ResetOutput = [this]() -> void {
        _nextOutputFrameStartTime = 0;
        _nextDeliveryFrameNb = 0;

        _frameRateCheckpointOutputFrameNb = 0;
        _currentOutputFrameRate = 0;
        _frameRateCheckpointDeliveryFrameNb = 0;
        _currentDeliveryFrameRate = 0;
    };

    Environment::GetInstance().Log(L"Start worker thread");

#ifdef _DEBUG
    SetThreadDescription(GetCurrentThread(), L"CSynthFilter Worker");
#endif

    ResetOutput();
    _isWorkerLatched = false;

    while (true) {
        if (_isFlushing) {
            _isWorkerLatched = true;
            _isWorkerLatched.notify_all();
            _isFlushing.wait(true);

            if (_isStopping) {
                break;
            }

            ResetOutput();
            _isWorkerLatched = false;
        }

        decltype(_outputFrames)::iterator iter;
        REFERENCE_TIME finalStop = 0;
        {
            std::shared_lock sharedOutputLock(_outputMutex);

            _deliverSampleCv.wait(sharedOutputLock, [this, &iter]() -> bool {
                if (_isFlushing) {
                    return true;
                }

                iter = _outputFrames.find(_nextDeliveryFrameNb);
                if (iter == _outputFrames.end()) {
                    return false;
                }

                return iter->second.frame != nullptr;
            });
            if (!_isFlushing && _nextDeliveryFrameNb == _lastOutputFrameNb)
                finalStop = _streamStopTime;
        }

        if (_isFlushing) {
            continue;
        }

        const VSMap *frameProps = AVSF_VPS_API->getFramePropertiesRO(iter->second.frame);
        int propGetError;
        const int sourceFrameNb = static_cast<int>(AVSF_VPS_API->mapGetInt(frameProps, FRAME_PROP_NAME_SOURCE_FRAME_NB, 0, &propGetError));
        // Interpolated frames inherit the left frame's metadata. A custom filter
        // can drop the source index; never attach frame zero's metadata by mistake.
        const int metadataFrameNb = propGetError == peSuccess ? sourceFrameNb : -1;

        _lastUsedSourceFrameNb = sourceFrameNb;
        _addInputSampleCv.notify_all();

        if (ATL::CComPtr<IMediaSample> outSample; PrepareOutputSample(outSample, iter->first, iter->second.frame, metadataFrameNb, finalStop)) {
#ifdef FRELIO_OBSERVER
            CRefTime before;
            REFERENCE_TIME pts=0, stop=0;
            bool timed = SUCCEEDED(outSample->GetTime(&pts,&stop)) && SUCCEEDED(_filter.StreamTime(before));
#endif
            const HRESULT hr = _filter.m_pOutput->Deliver(outSample);
#ifdef FRELIO_OBSERVER
            CRefTime after;
            if (timed && SUCCEEDED(_filter.StreamTime(after))) {
                Environment::GetInstance().Log(L"BENCH delivery %d %lld %lld", iter->first,
                    pts - static_cast<REFERENCE_TIME>(before), pts - static_cast<REFERENCE_TIME>(after));
            }
            probeRenderer(_filter.m_pOutput, iter->first);
            if (iter->first == 24 && _filter.m_pClock) {
                ATL::CComQIPtr<IBaseFilter> clock(_filter.m_pClock);
                FILTER_INFO info{};
                if (clock && SUCCEEDED(clock->QueryFilterInfo(&info))) {
                    Environment::GetInstance().Log(L"BENCH clock %ls", info.achName);
                    if (info.pGraph) info.pGraph->Release();
                } else {
                    Environment::GetInstance().Log(L"BENCH clock external");
                }
            }
#endif
            if (hr == S_OK) {
                RefreshDeliveryFrameRates(iter->first);
                Environment::GetInstance().Log(L"Deliver output sample %6d from source frame %6d", iter->first, sourceFrameNb);
            } else {
                Environment::GetInstance().Log(L"Output sample %6d rejected: %08lx", iter->first, hr);
            }
        }

        bool sendEos = false;
        {
            const std::unique_lock uniqueOutputLock(_outputMutex);
            Terminal::release(iter->second.frame);
            _outputFrames.erase(iter);
            if (_sendEosWhenEmpty && _outputFrames.empty()) {
                _sendEosWhenEmpty = false;
                sendEos = true;
            }
        }

        GarbageCollect(sourceFrameNb - 1 - std::min(sourceFrameNb, MainFrameServer::GetInstance().GetSourceRadius()));
        _nextDeliveryFrameNb += 1;
        if (sendEos && !_isFlushing) _filter.m_pOutput->DeliverEndOfStream();
    }

    Environment::GetInstance().Log(L"Stop worker thread");
}

}

#include "recorder.h"
#include "content.h"
#include "screen.h"
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <propvarutil.h>
#include <mmreg.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>
using Microsoft::WRL::ComPtr;

namespace recorder {
namespace {
constexpr UINT32 FrameRate=15;
constexpr UINT32 AudioBytesPerSecond=16000;
using Ticks=std::chrono::duration<LONGLONG,std::ratio<1,10000000>>;

std::atomic<bool> activeFlag{false};
std::atomic<bool> stopped{false};
std::atomic<bool> finished{false};
std::thread worker;
HANDLE readyEvent{};
std::mutex stateLock;
std::wstring failure;
Path lastMovie,lastFolder;
bool lastScanned{};
bool sessionSaved{};
bool sessionAudio{};
bool sessionAudioLost{};

struct Session {Path output;int left{},top{},sourceWidth{},sourceHeight{},width{},height{};};

std::wstring ErrorText(HRESULT hr){
    wchar_t* text{};
    if(SUCCEEDED(FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER|FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,hr,MAKELANGID(LANG_NEUTRAL,SUBLANG_DEFAULT),reinterpret_cast<wchar_t*>(&text),0,nullptr)) && text){
        std::wstring value(text);LocalFree(text);
        while(!value.empty() && (value.back()==L'\r' || value.back()==L'\n' || value.back()==L' '))value.pop_back();
        return value;
    }
    wchar_t code[32]{};swprintf_s(code,L"0x%08X",unsigned(hr));
    return code;
}
std::wstring Failure(const wchar_t* stage,HRESULT hr){return std::wstring(stage)+L": "+ErrorText(hr);}
void SetFailure(std::wstring text){std::lock_guard lock(stateLock);if(failure.empty())failure=std::move(text);}

struct AudioState {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    WAVEFORMATEX* mix{};
    UINT32 inputRate{},outputRate{},channels{};
    WORD bits{};
    bool floating{},pcm{};
    double phase{};
    std::atomic<bool> stop{false};
    std::atomic<bool> failed{false};
    HANDLE readyEvent{};
    std::thread thread;
    std::mutex lock;
    std::deque<std::vector<BYTE>> chunks;
    void Release(){
        stop=true;
        if(thread.joinable())thread.join();
        if(client)client->Stop();
        capture.Reset();client.Reset();
        if(readyEvent){CloseHandle(readyEvent);readyEvent=nullptr;}
        if(mix){CoTaskMemFree(mix);mix=nullptr;}
    }
};

// Default playback device in loopback mode: the sound the PC is playing, never
// the microphone. The capture client is polled on its own thread so the encoder
// thread can keep its 15 fps pace without dropping audio packets.
bool OpenAudio(AudioState& audio){
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr=CoCreateInstance(__uuidof(MMDeviceEnumerator),nullptr,CLSCTX_ALL,IID_PPV_ARGS(&enumerator));
    if(FAILED(hr))return false;
    ComPtr<IMMDevice> device;
    hr=enumerator->GetDefaultAudioEndpoint(eRender,eConsole,&device);
    if(FAILED(hr))return false;
    hr=device->Activate(__uuidof(IAudioClient),CLSCTX_ALL,nullptr,reinterpret_cast<void**>(audio.client.GetAddressOf()));
    if(FAILED(hr))return false;
    WAVEFORMATEX* mix{};
    hr=audio.client->GetMixFormat(&mix);
    if(FAILED(hr) || !mix)return false;
    audio.mix=mix;
    WORD tag=mix->wFormatTag;
    if(tag==WAVE_FORMAT_EXTENSIBLE && mix->cbSize>=22){
        auto* extended=reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mix);
        if(IsEqualGUID(extended->SubFormat,KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))tag=WAVE_FORMAT_IEEE_FLOAT;
        else if(IsEqualGUID(extended->SubFormat,KSDATAFORMAT_SUBTYPE_PCM))tag=WAVE_FORMAT_PCM;
    }
    audio.floating=tag==WAVE_FORMAT_IEEE_FLOAT;
    audio.pcm=tag==WAVE_FORMAT_PCM;
    audio.bits=mix->wBitsPerSample;
    audio.channels=mix->nChannels;
    audio.inputRate=mix->nSamplesPerSec;
    audio.outputRate=(audio.inputRate==44100 || audio.inputRate==48000)?audio.inputRate:48000;
    if(!audio.channels || !audio.inputRate)return false;
    if(!audio.floating && !(audio.pcm && (audio.bits==16 || audio.bits==32)))return false;
    hr=audio.client->Initialize(AUDCLNT_SHAREMODE_SHARED,AUDCLNT_STREAMFLAGS_LOOPBACK,1000000,0,mix,nullptr);
    if(FAILED(hr))return false;
    hr=audio.client->GetService(IID_PPV_ARGS(&audio.capture));
    if(FAILED(hr))return false;
    return true;
}

void ConvertFrames(const AudioState& audio,const BYTE* source,UINT32 frames,std::vector<short>& stereo){
    stereo.resize(size_t(frames)*2);
    auto sample=[&](UINT32 frame,UINT32 channel)->float{
        size_t index=size_t(frame)*audio.channels+channel;
        if(audio.floating)return std::clamp(reinterpret_cast<const float*>(source)[index],-1.f,1.f);
        if(audio.bits==16)return float(reinterpret_cast<const short*>(source)[index])/32768.f;
        return float(reinterpret_cast<const int*>(source)[index])/2147483648.f;
    };
    for(UINT32 i=0;i<frames;++i){
        float left=sample(i,0);
        float right=audio.channels>1?sample(i,1):left;
        stereo[size_t(i)*2]=short(std::lround(left*32767.f));
        stereo[size_t(i)*2+1]=short(std::lround(right*32767.f));
    }
}

// The AAC encoder takes mono or stereo PCM, so a multichannel mix is folded to
// its first two channels. Unusual sample rates are resampled to 48 kHz.
void Resample(AudioState& audio,const std::vector<short>& input,std::vector<short>& output){
    output.clear();
    if(audio.inputRate==audio.outputRate){output=input;return;}
    size_t frames=input.size()/2;
    if(!frames)return;
    double step=double(audio.inputRate)/double(audio.outputRate);
    double phase=audio.phase;
    while(phase+1.0<double(frames)){
        size_t index=size_t(phase);
        double fraction=phase-double(index);
        for(int channel=0;channel<2;++channel){
            double value=double(input[index*2+channel])*(1-fraction)+double(input[(index+1)*2+channel])*fraction;
            output.push_back(short(std::lround(value)));
        }
        phase+=step;
    }
    audio.phase=std::max(0.0,phase-double(frames));
}

void PushAudio(AudioState& audio,std::vector<short>& samples){
    if(samples.empty())return;
    std::vector<BYTE> bytes(samples.size()*sizeof(short));
    memcpy(bytes.data(),samples.data(),bytes.size());
    std::lock_guard lock(audio.lock);
    audio.chunks.push_back(std::move(bytes));
    // A stalled encoder must not grow memory without bound; five seconds is ample.
    while(audio.chunks.size()>600)audio.chunks.pop_front();
}

void AudioLoop(AudioState* audio){
    HRESULT com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    HRESULT hr=audio->client->Start();
    if(FAILED(hr)){
        audio->failed=true;
        if(audio->readyEvent)SetEvent(audio->readyEvent);
        if(SUCCEEDED(com))CoUninitialize();
        return;
    }
    if(audio->readyEvent)SetEvent(audio->readyEvent);
    std::vector<short> stereo,resampled;
    while(!audio->stop.load()){
        UINT32 packet=0;
        hr=audio->capture->GetNextPacketSize(&packet);
        while(SUCCEEDED(hr) && packet){
            BYTE* data{};UINT32 frames{};DWORD flags{};
            hr=audio->capture->GetBuffer(&data,&frames,&flags,nullptr,nullptr);
            if(FAILED(hr))break;
            if(frames){
                if((flags&AUDCLNT_BUFFERFLAGS_SILENT) || !data)stereo.assign(size_t(frames)*2,0);
                else ConvertFrames(*audio,data,frames,stereo);
                Resample(*audio,stereo,resampled);
                PushAudio(*audio,resampled);
            }
            audio->capture->ReleaseBuffer(frames);
            hr=audio->capture->GetNextPacketSize(&packet);
        }
        if(FAILED(hr)){audio->failed=true;break;}
        Sleep(4);
    }
    audio->client->Stop();
    if(SUCCEEDED(com))CoUninitialize();
}

HRESULT AddAudioStream(IMFSinkWriter* writer,const AudioState& audio,DWORD& stream){
    ComPtr<IMFMediaType> output;
    HRESULT hr=MFCreateMediaType(&output);
    if(SUCCEEDED(hr))hr=output->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);
    if(SUCCEEDED(hr))hr=output->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_AAC);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,audio.outputRate);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,2);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,AudioBytesPerSecond);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE,0);
    if(SUCCEEDED(hr))hr=writer->AddStream(output.Get(),&stream);
    ComPtr<IMFMediaType> input;
    if(SUCCEEDED(hr))hr=MFCreateMediaType(&input);
    if(SUCCEEDED(hr))hr=input->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio);
    if(SUCCEEDED(hr))hr=input->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_PCM);
    if(SUCCEEDED(hr))hr=input->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16);
    if(SUCCEEDED(hr))hr=input->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,audio.outputRate);
    if(SUCCEEDED(hr))hr=input->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,2);
    if(SUCCEEDED(hr))hr=input->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,4);
    if(SUCCEEDED(hr))hr=input->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,audio.outputRate*4);
    if(SUCCEEDED(hr))hr=input->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT,TRUE);
    if(SUCCEEDED(hr))hr=writer->SetInputMediaType(stream,input.Get(),nullptr);
    return hr;
}

HRESULT CreateSink(const Path& path,UINT32 width,UINT32 height,UINT32 rateNum,UINT32 rateDen,
                   const AudioState* audio,IMFMediaType* passthrough,ComPtr<IMFSinkWriter>& writer,
                   DWORD& videoStream,DWORD& audioStream){
    HRESULT hr=MFCreateSinkWriterFromURL(path.c_str(),nullptr,nullptr,&writer);
    if(FAILED(hr))return hr;
    if(audio){
        hr=AddAudioStream(writer.Get(),*audio,audioStream);
        if(FAILED(hr))return hr;
    }else if(passthrough){
        hr=writer->AddStream(passthrough,&audioStream);
        if(SUCCEEDED(hr))hr=writer->SetInputMediaType(audioStream,passthrough,nullptr);
        if(FAILED(hr))return hr;
    }
    ComPtr<IMFMediaType> output;hr=MFCreateMediaType(&output);
    if(SUCCEEDED(hr))hr=output->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    if(SUCCEEDED(hr))hr=output->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_AVG_BITRATE,std::max<UINT32>(2000000,width*height*4));
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    if(SUCCEEDED(hr))hr=MFSetAttributeSize(output.Get(),MF_MT_FRAME_SIZE,width,height);
    if(SUCCEEDED(hr))hr=MFSetAttributeRatio(output.Get(),MF_MT_FRAME_RATE,rateNum?rateNum:30,rateDen?rateDen:1);
    if(SUCCEEDED(hr))hr=MFSetAttributeRatio(output.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_MPEG2_PROFILE,eAVEncH264VProfile_Main);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_YUV_MATRIX,MFVideoTransferMatrix_BT709);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_VIDEO_PRIMARIES,MFVideoPrimaries_BT709);
    if(SUCCEEDED(hr))hr=output->SetUINT32(MF_MT_TRANSFER_FUNCTION,MFVideoTransFunc_709);
    if(SUCCEEDED(hr))hr=writer->AddStream(output.Get(),&videoStream);
    ComPtr<IMFMediaType> input;
    if(SUCCEEDED(hr))hr=MFCreateMediaType(&input);
    if(SUCCEEDED(hr))hr=input->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    if(SUCCEEDED(hr))hr=input->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_NV12);
    if(SUCCEEDED(hr))hr=input->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    if(SUCCEEDED(hr))hr=MFSetAttributeSize(input.Get(),MF_MT_FRAME_SIZE,width,height);
    if(SUCCEEDED(hr))hr=MFSetAttributeRatio(input.Get(),MF_MT_FRAME_RATE,rateNum?rateNum:30,rateDen?rateDen:1);
    if(SUCCEEDED(hr))hr=MFSetAttributeRatio(input.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
    if(SUCCEEDED(hr))hr=writer->SetInputMediaType(videoStream,input.Get(),nullptr);
    if(SUCCEEDED(hr))hr=writer->BeginWriting();
    return hr;
}

bool WriteAudio(IMFSinkWriter* writer,DWORD stream,AudioState& audio,LONGLONG& frames){
    std::deque<std::vector<BYTE>> chunks;
    {std::lock_guard lock(audio.lock);chunks.swap(audio.chunks);}
    for(auto& bytes:chunks){
        UINT32 count=UINT32(bytes.size()/4);
        if(!count)continue;
        ComPtr<IMFMediaBuffer> buffer;
        HRESULT hr=MFCreateMemoryBuffer(UINT32(bytes.size()),&buffer);
        BYTE* target{};
        if(SUCCEEDED(hr))hr=buffer->Lock(&target,nullptr,nullptr);
        if(SUCCEEDED(hr)){memcpy(target,bytes.data(),bytes.size());buffer->Unlock();hr=buffer->SetCurrentLength(UINT32(bytes.size()));}
        ComPtr<IMFSample> sample;
        if(SUCCEEDED(hr))hr=MFCreateSample(&sample);
        if(SUCCEEDED(hr))hr=sample->AddBuffer(buffer.Get());
        LONGLONG start=frames*10000000/audio.outputRate;
        frames+=count;
        LONGLONG end=frames*10000000/audio.outputRate;
        if(SUCCEEDED(hr))hr=sample->SetSampleTime(start);
        if(SUCCEEDED(hr))hr=sample->SetSampleDuration(end-start);
        if(SUCCEEDED(hr))hr=writer->WriteSample(stream,sample.Get());
        if(FAILED(hr))return false;
    }
    return true;
}

void ToNv12(const BYTE* source,int stride,BYTE* destination,int width,int height){
    BYTE* luma=destination;BYTE* chroma=destination+size_t(width)*height;
    for(int y=0;y<height;y+=2){
        const BYTE* row0=source+size_t(y)*stride;
        const BYTE* row1=source+size_t(y+1)*stride;
        BYTE* out0=luma+size_t(y)*width;
        BYTE* out1=luma+size_t(y+1)*width;
        for(int x=0;x<width;x+=2){
            const BYTE* a=row0+size_t(x)*4;const BYTE* b=a+4;
            const BYTE* c=row1+size_t(x)*4;const BYTE* d=c+4;
            int b0=a[0],g0=a[1],r0=a[2];
            int b1=b[0],g1=b[1],r1=b[2];
            int b2=c[0],g2=c[1],r2=c[2];
            int b3=d[0],g3=d[1],r3=d[2];
            int y0=((47*r0+157*g0+16*b0+128)>>8)+16;
            int y1=((47*r1+157*g1+16*b1+128)>>8)+16;
            int y2=((47*r2+157*g2+16*b2+128)>>8)+16;
            int y3=((47*r3+157*g3+16*b3+128)>>8)+16;
            out0[x]=BYTE(std::clamp(y0,16,235));out0[x+1]=BYTE(std::clamp(y1,16,235));
            out1[x]=BYTE(std::clamp(y2,16,235));out1[x+1]=BYTE(std::clamp(y3,16,235));
            int r=(r0+r1+r2+r3+2)>>2,g=(g0+g1+g2+g3+2)>>2,bl=(b0+b1+b2+b3+2)>>2;
            int cb=128+((-25*r-85*g+110*bl)>>8);
            int cr=128+((110*r-100*g-10*bl)>>8);
            BYTE* uv=chroma+size_t(y/2)*width+x;
            uv[0]=BYTE(std::clamp(cb,16,240));uv[1]=BYTE(std::clamp(cr,16,240));
        }
    }
}

void CaptureLoop(Session session){
    HRESULT com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    HRESULT hr=MFStartup(MF_VERSION);
    if(FAILED(hr)){
        SetFailure(Failure(L"Media Foundation",hr));finished=true;if(readyEvent)SetEvent(readyEvent);
        if(SUCCEEDED(com))CoUninitialize();return;
    }
    AudioState audio;
    bool audioReady=OpenAudio(audio);
    if(audioReady){
        audio.readyEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if(!audio.readyEvent)audioReady=false;
        else{
            audio.stop=false;
            try{audio.thread=std::thread(AudioLoop,&audio);}
            catch(...){audioReady=false;audio.Release();}
        }
        if(audioReady && (WaitForSingleObject(audio.readyEvent,2000)!=WAIT_OBJECT_0 || audio.failed.load())){
            audio.Release();
            audioReady=false;
        }
    }
    ComPtr<IMFSinkWriter> writer;DWORD videoStream=0,audioStream=DWORD(-1);
    hr=CreateSink(session.output,UINT32(session.width),UINT32(session.height),FrameRate,1,
                  audioReady?&audio:nullptr,nullptr,writer,videoStream,audioStream);
    if(FAILED(hr) && audioReady){
        // Without an AAC encoder the clip is still useful; keep the video.
        writer.Reset();DeleteFileW(session.output.c_str());
        audio.Release();
        audioReady=false;audioStream=DWORD(-1);
        hr=CreateSink(session.output,UINT32(session.width),UINT32(session.height),FrameRate,1,
                      nullptr,nullptr,writer,videoStream,audioStream);
    }
    if(FAILED(hr)){
        SetFailure(Failure(L"Encoder",hr));
        {std::lock_guard lock(stateLock);sessionAudio=false;}
        audio.Release();writer.Reset();DeleteFileW(session.output.c_str());MFShutdown();
        if(SUCCEEDED(com))CoUninitialize();
        finished=true;if(readyEvent)SetEvent(readyEvent);return;
    }
    {std::lock_guard lock(stateLock);sessionAudio=audioReady;}
    BITMAPINFO info{};info.bmiHeader={sizeof(BITMAPINFOHEADER),session.width,-session.height,1,32,BI_RGB};
    void* pixels{};HDC memory=CreateCompatibleDC(nullptr);
    HBITMAP bitmap=memory?CreateDIBSection(memory,&info,DIB_RGB_COLORS,&pixels,nullptr,0):nullptr;
    HDC screen=GetDC(nullptr);
    if(!memory || !bitmap || !pixels || !screen){
        if(bitmap)DeleteObject(bitmap);if(memory)DeleteDC(memory);if(screen)ReleaseDC(nullptr,screen);
        SetFailure(L"Could not read the screen");audio.Release();writer->Finalize();writer.Reset();DeleteFileW(session.output.c_str());MFShutdown();
        {std::lock_guard lock(stateLock);sessionAudio=false;}
        if(SUCCEEDED(com))CoUninitialize();
        finished=true;if(readyEvent)SetEvent(readyEvent);return;
    }
    auto old=SelectObject(memory,bitmap);
    SetStretchBltMode(memory,COLORONCOLOR);
    std::vector<BYTE> nv12(size_t(session.width)*session.height*3/2);
    // Drop the short pre-roll captured while the encoder was being created so the
    // first sound sample and the first frame start together.
    if(audioReady){std::lock_guard lock(audio.lock);audio.chunks.clear();}
    if(readyEvent)SetEvent(readyEvent);
    auto started=std::chrono::steady_clock::now();
    auto next=started;
    LONGLONG sampleTime=0;
    LONGLONG audioFrames=0;
    UINT frames=0;
    bool captureOk=true;
    while(!stopped.load()){
        BOOL captured=session.width==session.sourceWidth && session.height==session.sourceHeight?
            BitBlt(memory,0,0,session.width,session.height,screen,session.left,session.top,SRCCOPY|CAPTUREBLT):
            StretchBlt(memory,0,0,session.width,session.height,screen,session.left,session.top,
                       session.sourceWidth,session.sourceHeight,SRCCOPY|CAPTUREBLT);
        if(!captured){SetFailure(L"Could not read the screen");captureOk=false;break;}
        CURSORINFO cursor{sizeof(cursor)};
        if(GetCursorInfo(&cursor) && (cursor.flags&CURSOR_SHOWING) && cursor.hCursor){
            float sx=float(session.width)/std::max(1,session.sourceWidth),sy=float(session.height)/std::max(1,session.sourceHeight);
            int cx=int((cursor.ptScreenPos.x-session.left)*sx),cy=int((cursor.ptScreenPos.y-session.top)*sy);
            int cw=std::max(1,int(GetSystemMetrics(SM_CXCURSOR)*sx)),ch=std::max(1,int(GetSystemMetrics(SM_CYCURSOR)*sy));
            DrawIconEx(memory,cx,cy,cursor.hCursor,cw,ch,0,nullptr,DI_NORMAL);
        }
        ToNv12(static_cast<const BYTE*>(pixels),session.width*4,nv12.data(),session.width,session.height);
        ComPtr<IMFMediaBuffer> buffer;
        hr=MFCreateMemoryBuffer(DWORD(nv12.size()),&buffer);
        BYTE* target{};
        if(SUCCEEDED(hr))hr=buffer->Lock(&target,nullptr,nullptr);
        if(SUCCEEDED(hr)){memcpy(target,nv12.data(),nv12.size());buffer->Unlock();hr=buffer->SetCurrentLength(DWORD(nv12.size()));}
        ComPtr<IMFSample> sample;
        if(SUCCEEDED(hr))hr=MFCreateSample(&sample);
        if(SUCCEEDED(hr))hr=sample->AddBuffer(buffer.Get());
        auto elapsed=std::chrono::duration_cast<Ticks>(std::chrono::steady_clock::now()-started).count();
        if(elapsed<=sampleTime)sampleTime++;
        else sampleTime=elapsed;
        if(SUCCEEDED(hr))hr=sample->SetSampleTime(sampleTime);
        if(SUCCEEDED(hr))hr=sample->SetSampleDuration(10000000/FrameRate);
        if(SUCCEEDED(hr))hr=writer->WriteSample(videoStream,sample.Get());
        if(FAILED(hr)){SetFailure(Failure(L"Encoding",hr));break;}
        if(audioReady && (audio.failed.load() || !WriteAudio(writer.Get(),audioStream,audio,audioFrames))){
            // Keep the video going if the audio device disappears mid-recording.
            audio.Release();
            audioReady=false;
            {std::lock_guard lock(stateLock);sessionAudio=false;sessionAudioLost=true;}
        }
        ++frames;
        next+=std::chrono::microseconds(1000000/FrameRate);
        auto now=std::chrono::steady_clock::now();
        if(next>now)std::this_thread::sleep_for(next-now);else next=now;
    }
    if(audioReady){
        audio.stop=true;
        if(audio.thread.joinable())audio.thread.join();
        WriteAudio(writer.Get(),audioStream,audio,audioFrames);
    }
    SelectObject(memory,old);DeleteObject(bitmap);DeleteDC(memory);ReleaseDC(nullptr,screen);
    hr=writer->Finalize();
    bool ok=captureOk && SUCCEEDED(hr) && frames>0;
    if(FAILED(hr))SetFailure(Failure(L"Finishing the recording",hr));
    if(frames==0)SetFailure(L"No frames were captured");
    audio.Release();
    writer.Reset();MFShutdown();
    if(SUCCEEDED(com))CoUninitialize();
    if(ok){std::lock_guard lock(stateLock);lastMovie=session.output;lastFolder=session.output.parent_path();sessionSaved=true;}
    else DeleteFileW(session.output.c_str());
    finished=true;
}

void Report(){
    Path out;bool saved{};std::wstring message;
    {std::lock_guard lock(stateLock);out=lastMovie;saved=sessionSaved;message=failure;}
    if(saved && !out.empty()){
        bool lost{};
        {std::lock_guard lock(stateLock);lost=sessionAudioLost;}
        content::notice(L"Recording saved",out.filename().wstring()+(lost?L" · sound stopped":L""));
    }else content::notice(L"Recording failed",message.empty()?L"No video was captured":message);
}

void Consume(){
    if(!activeFlag.load() || !finished.load())return;
    if(worker.joinable())worker.join();
    activeFlag=false;finished=false;
    Report();
}
}

bool start(int display){
    if(activeFlag.load())return true;
    if(worker.joinable())worker.join();
    screen::Bounds bounds;
    bool found=false;
    if(display>=0){
        auto monitors=screen::displays();
        if(size_t(display)<monitors.size())found=screen::bounds(monitors[display],bounds);
    }
    if(!found && !screen::bounds(bounds)){
        std::lock_guard lock(stateLock);failure=L"No display is available";return false;
    }
    int left=bounds.left,top=bounds.top,width=bounds.width,height=bounds.height;
    float scale=std::min(1.f,std::min(1920.f/width,1080.f/height));
    int outW=int(width*scale)&~1,outH=int(height*scale)&~1;
    outW=std::max(2,outW);outH=std::max(2,outH);
    Path output=content::newCapturePath(L"mp4");
    {std::lock_guard lock(stateLock);failure.clear();sessionSaved=false;sessionAudio=false;sessionAudioLost=false;}
    stopped=false;finished=false;activeFlag=true;
    readyEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!readyEvent){activeFlag=false;std::lock_guard lock(stateLock);failure=L"Could not create the recorder event";return false;}
    Session session{output,left,top,width,height,outW,outH};
    try{worker=std::thread([session]{CaptureLoop(session);});}
    catch(...){
        activeFlag=false;CloseHandle(readyEvent);readyEvent=nullptr;
        std::lock_guard lock(stateLock);failure=L"Could not start the recording thread";return false;
    }
    DWORD wait=WaitForSingleObject(readyEvent,6000);
    CloseHandle(readyEvent);readyEvent=nullptr;
    if(wait!=WAIT_OBJECT_0 || finished.load()){
        stopped=true;
        if(worker.joinable())worker.join();
        activeFlag=false;finished=false;
        std::lock_guard lock(stateLock);
        if(failure.empty())failure=L"The encoder did not start";
        return false;
    }
    return true;
}

void stop(){
    if(!activeFlag.load())return;
    stopped=true;
    if(worker.joinable())worker.join();
    activeFlag=false;finished=false;
    Report();
}

bool active(){return activeFlag.load();}

bool hasAudio(){
    std::lock_guard lock(stateLock);
    return sessionAudio;
}

void check(){
    Consume();
}

Path last(){
    auto folder=content::videoFolder();
    std::lock_guard lock(stateLock);
    if(folder!=lastFolder){lastFolder=folder;lastMovie.clear();lastScanned=false;}
    if(!lastMovie.empty())return lastMovie;
    if(lastScanned)return {};
    lastScanned=true;
    auto newest=[&](const Path& target){
        Path found;
        if(target.empty())return found;
        std::error_code error;
        std::filesystem::file_time_type stamp=std::filesystem::file_time_type::min();
        for(std::filesystem::directory_iterator it(target,error),end;it!=end && !error;it.increment(error)){
            if(it->path().extension()!=L".mp4" || it->path().filename().wstring().rfind(L"Capture-",0)!=0)continue;
            if(!it->is_regular_file(error)){error.clear();continue;}
            auto time=it->last_write_time(error);
            if(error){error.clear();continue;}
            if(found.empty() || time>stamp){found=it->path();stamp=time;}
        }
        return found;
    };
    lastMovie=newest(folder);
    // Existing clips from the pre-folder build remain trimmable while the default
    // destination is selected. A deliberately chosen empty folder stays empty.
    if(lastMovie.empty() && folder==content::defaultVideoFolder())lastMovie=newest(content::legacyVideoFolder());
    return lastMovie;
}

std::wstring error(){
    std::lock_guard lock(stateLock);
    return failure;
}

double duration(const Path& file){
    if(FAILED(MFStartup(MF_VERSION)))return 0;
    ComPtr<IMFSourceReader> reader;
    HRESULT hr=MFCreateSourceReaderFromURL(file.c_str(),nullptr,&reader);
    PROPVARIANT value{};double seconds=0;
    if(SUCCEEDED(hr))hr=reader->GetPresentationAttribute(DWORD(MF_SOURCE_READER_MEDIASOURCE),MF_PD_DURATION,&value);
    if(SUCCEEDED(hr) && value.vt==VT_UI8)seconds=double(value.uhVal.QuadPart)/10000000.0;
    if(SUCCEEDED(hr) && value.vt==VT_I8)seconds=double(value.hVal.QuadPart)/10000000.0;
    PropVariantClear(&value);reader.Reset();MFShutdown();
    return seconds;
}

bool trim(const Path& source,double start,double end,Path& output){
    output.clear();
    if(start<0)start=0;
    if(end<=start+0.05)return false;
    HRESULT hr=MFStartup(MF_VERSION);
    if(FAILED(hr))return false;
    ComPtr<IMFAttributes> attributes;
    hr=MFCreateAttributes(&attributes,1);
    if(SUCCEEDED(hr))hr=attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING,TRUE);
    ComPtr<IMFSourceReader> reader;
    if(SUCCEEDED(hr))hr=MFCreateSourceReaderFromURL(source.c_str(),attributes.Get(),&reader);
    if(SUCCEEDED(hr))hr=reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS),FALSE);
    if(SUCCEEDED(hr))hr=reader->SetStreamSelection(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),TRUE);
    ComPtr<IMFMediaType> native;
    if(SUCCEEDED(hr))hr=reader->GetNativeMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),0,&native);
    UINT32 width=0,height=0,rateNum=30,rateDen=1;
    if(SUCCEEDED(hr))hr=MFGetAttributeSize(native.Get(),MF_MT_FRAME_SIZE,&width,&height);
    if(SUCCEEDED(hr))MFGetAttributeRatio(native.Get(),MF_MT_FRAME_RATE,&rateNum,&rateDen);
    if(SUCCEEDED(hr) && (!width || !height || (width&1) || (height&1) || !rateNum || !rateDen))hr=E_INVALIDARG;
    ComPtr<IMFMediaType> decoded;
    if(SUCCEEDED(hr))hr=MFCreateMediaType(&decoded);
    if(SUCCEEDED(hr))hr=decoded->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    if(SUCCEEDED(hr))hr=decoded->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_NV12);
    if(SUCCEEDED(hr))hr=decoded->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
    if(SUCCEEDED(hr))hr=MFSetAttributeSize(decoded.Get(),MF_MT_FRAME_SIZE,width,height);
    if(SUCCEEDED(hr))hr=MFSetAttributeRatio(decoded.Get(),MF_MT_FRAME_RATE,rateNum,rateDen);
    if(SUCCEEDED(hr))hr=reader->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),nullptr,decoded.Get());
    LONGLONG startTicks=LONGLONG(start*10000000.0),endTicks=LONGLONG(end*10000000.0),base=-1;
    // Carry the recorded AAC track across the cut unchanged when the source has one.
    // The seek is proven before the stream is attached, so a failed seek cannot
    // leave the trimmed file with an empty audio track.
    ComPtr<IMFSourceReader> audioReader;
    ComPtr<IMFMediaType> audioType;
    bool haveAudio=false;
    if(SUCCEEDED(hr) && SUCCEEDED(MFCreateSourceReaderFromURL(source.c_str(),nullptr,&audioReader)) &&
       SUCCEEDED(audioReader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS),FALSE)) &&
       SUCCEEDED(audioReader->SetStreamSelection(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM),TRUE)) &&
       SUCCEEDED(audioReader->GetNativeMediaType(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM),0,&audioType))){
        PROPVARIANT position{};position.vt=VT_I8;position.hVal.QuadPart=startTicks;
        haveAudio=SUCCEEDED(audioReader->SetCurrentPosition(GUID_NULL,position));
    }
    ComPtr<IMFSinkWriter> writer;DWORD stream=0,unusedAudio=DWORD(-1);
    Path target;
    bool keepAudio=false;
    if(SUCCEEDED(hr)){
        target=content::newCapturePath(L"mp4");
        if(haveAudio){
            hr=CreateSink(target,width,height,rateNum,rateDen,nullptr,audioType.Get(),writer,stream,unusedAudio);
            if(SUCCEEDED(hr))keepAudio=true;
            else{writer.Reset();DeleteFileW(target.c_str());stream=0;unusedAudio=DWORD(-1);hr=S_OK;}
        }
        if(SUCCEEDED(hr) && !keepAudio)
            hr=CreateSink(target,width,height,rateNum,rateDen,nullptr,nullptr,writer,stream,unusedAudio);
    }
    if(SUCCEEDED(hr)){
        PROPVARIANT position{};position.vt=VT_I8;position.hVal.QuadPart=startTicks;
        hr=reader->SetCurrentPosition(GUID_NULL,position);
    }
    if(SUCCEEDED(hr)){
        UINT count=0;
        while(SUCCEEDED(hr)){
            DWORD actual=0,flags=0;LONGLONG stamp=0;ComPtr<IMFSample> sample;
            hr=reader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),0,&actual,&flags,&stamp,&sample);
            if(hr==MF_E_END_OF_STREAM){hr=S_OK;break;}
            if(FAILED(hr) || (flags&MF_SOURCE_READERF_ENDOFSTREAM))break;
            if(!sample)continue;
            if(stamp<startTicks)continue;
            if(stamp>=endTicks)break;
            if(base<0)base=stamp;
            hr=sample->SetSampleTime(stamp-base);
            if(SUCCEEDED(hr))hr=writer->WriteSample(stream,sample.Get());
            if(SUCCEEDED(hr))++count;
        }
        if(SUCCEEDED(hr) && keepAudio){
            if(base<0)base=startTicks;
            for(;;){
                DWORD flags=0;LONGLONG stamp=0;ComPtr<IMFSample> sample;
                HRESULT audioHr=audioReader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM),0,nullptr,&flags,&stamp,&sample);
                if(audioHr==MF_E_END_OF_STREAM){audioHr=S_OK;break;}
                if(FAILED(audioHr) || (flags&MF_SOURCE_READERF_ENDOFSTREAM))break;
                if(!sample)continue;
                if(stamp<startTicks)continue;
                if(stamp>=endTicks)break;
                if(stamp<base)continue;
                audioHr=sample->SetSampleTime(stamp-base);
                if(SUCCEEDED(audioHr))audioHr=writer->WriteSample(unusedAudio,sample.Get());
                if(FAILED(audioHr))break;
            }
        }
        if(SUCCEEDED(hr))hr=writer->Finalize();
        if(SUCCEEDED(hr) && count)output=target;
    }
    writer.Reset();
    if(output.empty() && !target.empty())DeleteFileW(target.c_str());
    reader.Reset();native.Reset();decoded.Reset();attributes.Reset();
    audioReader.Reset();audioType.Reset();
    MFShutdown();
    if(!output.empty()){std::lock_guard lock(stateLock);lastMovie=output;lastFolder=output.parent_path();lastScanned=true;}
    return !output.empty();
}
}

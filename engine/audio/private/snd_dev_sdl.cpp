//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: 
//
//===========================================================================//

#include "audio_pch.h"

#if !DEDICATED

#include "tier0/dynfunction.h"
#include "video//ivideoservices.h"
#include "../../sys_dll.h"

#include <cstdint>

#include "include/SDL3/SDL.h"

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

extern bool snd_firsttime;
// dimhotepus: Bounds-safe volumes.
extern bool MIX_ScaleChannelVolume( paintbuffer_t *ppaint, channel_t *pChannel, int (&volume)[CCHANVOLUMES], int mixchans );
extern void S_SpatializeChannel( int pVolume[CCHANVOLUMES/2], int master_vol, const Vector *psourceDir, float gain, float mono );

// 64K is about 1/3 second at 16-bit, stereo, 44100 Hz
// 44k: UNDONE - need to double buffers now that we're playing back at 44100?
constexpr inline int WAV_BUFFERS{ 64 };
constexpr inline int WAV_BUFFER_SIZE{ 0x0400 };

#if 0
#define debugsdl printf
#else
static inline void debugsdl(const char *fmt, ...) {}
#endif


//-----------------------------------------------------------------------------
//
// NOTE: This only allows 16-bit, stereo wave out  (!!! FIXME: but SDL supports 7.1, etc, too!)
//
//-----------------------------------------------------------------------------
class CAudioDeviceSDLAudio : public CAudioDeviceBase
{
public:
	CAudioDeviceSDLAudio();
	virtual ~CAudioDeviceSDLAudio();

	bool        IsActive() override;
	bool        Init() override;
	void        Shutdown() override;
	void        PaintEnd() override;
	int         GetOutputPosition() override;
	void        ChannelReset( int entnum, int channelIndex, float distanceMod ) override;
	void        Pause() override;
	void        UnPause() override;
	float       MixDryVolume() override;
	bool        Should3DMix() override;
	void        StopAllSounds() override;

	int         PaintBegin( float mixAheadTime, int soundtime, int paintedtime ) override;
	void        ClearBuffer() override;
	void        MixBegin( int sampleCount ) override;
	void        MixUpsample( int sampleCount, int filtertype ) override;
	void        Mix8Mono( channel_t *pChannel, char *pData, int outputOffset, int inputOffset, fixedint rateScaleFix, int outCount, int timecompress ) override;
	void        Mix8Stereo( channel_t *pChannel, char *pData, int outputOffset, int inputOffset, fixedint rateScaleFix, int outCount, int timecompress ) override;
	void        Mix16Mono( channel_t *pChannel, short *pData, int outputOffset, int inputOffset, fixedint rateScaleFix, int outCount, int timecompress ) override;
	void        Mix16Stereo( channel_t *pChannel, short *pData, int outputOffset, int inputOffset, fixedint rateScaleFix, int outCount, int timecompress ) override;

	void        TransferSamples( int end ) override;
	void        SpatializeChannel( int volume[CCHANVOLUMES/2], int master_vol, const Vector& sourceDir, float gain, float mono ) override;
	void        ApplyDSPEffects( int idsp, portable_samplepair_t *pbuffront, portable_samplepair_t *pbufrear, portable_samplepair_t *pbufcenter, int samplecount ) override;

	const char *DeviceName() override { return "SDL"; }
	int         DeviceChannels() override { return 2; }
	int         DeviceSampleBits() override { return 16; }
	int         DeviceSampleBytes() override { return 2; }
	int         DeviceDmaSpeed() override { return SOUND_DMA_SPEED; }
	int         DeviceSampleCount() override { return m_deviceSampleCount; }

private:
	SDL_AudioDeviceID m_devId;
	SDL_AudioStream *m_stream;
	SDL_AudioSpec m_spec;
	// dimhotepus: True only if WE initialized SDL audio subsystem, so we quit exactly what we init.
	bool m_bInitedSdlAudio;

	static void SDLCALL AudioCallbackEntry(void *userdata, SDL_AudioStream *stream, int additional_amount, int total_amount);
	void AudioCallback(SDL_AudioStream *stream, int numBytes);

	void	OpenWaveOut();
	void	CloseWaveOut();
	void	AllocateOutputBuffers();
	void	FreeOutputBuffers();
	bool	ValidWaveOut() const;

	int			m_deviceSampleCount;

	int			m_buffersSent;
	int			m_pauseCount;
	int			m_readPos;
	int			m_partialWrite;

	// Memory for the wave data
	uint8_t		*m_pBuffer;

	// dimhotepus: SDL3 has no acquire/flush buffer API, so the callback
	// stages its slice here before handing it to SDL_PutAudioStreamData().
	uint8_t		*m_pScratch;
};

static CAudioDeviceSDLAudio *g_wave = NULL;

//-----------------------------------------------------------------------------
// Constructor (just lookup SDL entry points, real work happens in this->Init())
//-----------------------------------------------------------------------------
CAudioDeviceSDLAudio::CAudioDeviceSDLAudio()
{
	m_devId = 0;
	m_stream = nullptr;
	m_pBuffer = nullptr;
	m_pScratch = nullptr;
	m_bInitedSdlAudio = false;
	m_deviceSampleCount = 0;
}

//-----------------------------------------------------------------------------
// Destructor. Make sure our global pointer gets set to NULL.
//-----------------------------------------------------------------------------
CAudioDeviceSDLAudio::~CAudioDeviceSDLAudio()
{
	g_wave = NULL;
}

//-----------------------------------------------------------------------------
// Class factory
//-----------------------------------------------------------------------------
IAudioDevice *Audio_CreateSDLAudioDevice()
{
	if ( !g_wave )
	{
		g_wave = new CAudioDeviceSDLAudio;
		Assert( g_wave );
	}

	if ( g_wave && !g_wave->Init() )
	{
		delete g_wave;
		g_wave = NULL;
	}

	return g_wave;
}


//-----------------------------------------------------------------------------
// Init, shutdown
//-----------------------------------------------------------------------------
bool CAudioDeviceSDLAudio::Init()
{
	// If we've already got a device open, then return. This allows folks to call
	//	Audio_CreateSDLAudioDevice() multiple times. CloseWaveOut() will free the
	//  device, and set m_devId to 0.
	if( m_devId )
		return true;

	m_bSurround = false;
	m_bSurroundCenter = false;
	m_bHeadphone = false;
	m_buffersSent = 0;
	m_pauseCount = 0;
	m_pBuffer = NULL;
	m_pScratch = NULL;
	m_readPos = 0;
	m_partialWrite = 0;
	m_devId = 0;

	OpenWaveOut();

	if ( snd_firsttime )
	{
		DevMsg( "SDL sound initialized\n" );
	}

	return ValidWaveOut();
}

void CAudioDeviceSDLAudio::Shutdown()
{
	CloseWaveOut();
}


//-----------------------------------------------------------------------------
// WAV out device
//-----------------------------------------------------------------------------
inline bool CAudioDeviceSDLAudio::ValidWaveOut() const 
{ 
	return m_devId != 0;
}


//-----------------------------------------------------------------------------
// Opens the windows wave out device
//-----------------------------------------------------------------------------
void CAudioDeviceSDLAudio::OpenWaveOut()
{
	debugsdl("SDLAUDIO: OpenWaveOut...\n");

#ifndef WIN32
	char appname[ 256 ];
	KeyValuesAD modinfo( "ModInfo" );

	if ( modinfo->LoadFromFile( g_pFileSystem, "gameinfo.txt" ) )
		V_strcpy_safe( appname, modinfo->GetString( "game" ) );
	else
		V_strcpy_safe( appname, "Source1 Game" );

	// Set these environment variables, in case we're using PulseAudio.
	setenv("PULSE_PROP_application.name", appname, 1);
	setenv("PULSE_PROP_media.role", "game", 1);
#endif

	// !!! FIXME: specify channel map, etc
	// !!! FIXME: set properties (role, icon, etc).

	//#define SDLAUDIO_FAIL(fnstr) do { DevWarning(fnstr " failed"); CloseWaveOut(); return; } while (false)
	//#define SDLAUDIO_FAIL(fnstr) do { printf("SDLAUDIO: " fnstr " failed: %s\n", SDL_GetError ? SDL_GetError() : "???"); CloseWaveOut(); return; } while (false)
	#define SDLAUDIO_FAIL(fnstr) do { const char *err = SDL_GetError(); Warning("SDLAUDIO: " fnstr " failed: %s\n", err ? err : "???"); CloseWaveOut(); return; } while (false)

	if (!SDL_WasInit(SDL_INIT_AUDIO))
	{
		if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
			SDLAUDIO_FAIL("SDL_InitSubSystem(SDL_INIT_AUDIO)");

		m_bInitedSdlAudio = true;
	}

	debugsdl("SDLAUDIO: Using SDL audio target '%s'\n", SDL_GetCurrentAudioDriver());

	// Open an audio device...
	//  !!! FIXME: let user specify a device?
	// !!! FIXME: we can handle quad, 5.1, 7.1, etc here.
	// dimhotepus: SDL3 port.
	SDL_zero(m_spec);
	m_spec.freq = SOUND_DMA_SPEED;
	m_spec.format = SDL_AUDIO_S16;
	m_spec.channels = 2;

	m_stream = SDL_OpenAudioDeviceStream( SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &m_spec,
		&CAudioDeviceSDLAudio::AudioCallbackEntry, this );

	if (!m_stream)
		SDLAUDIO_FAIL("SDL_OpenAudioDeviceStream()");

	m_devId = SDL_GetAudioStreamDevice( m_stream );
	if (!m_devId)
		SDLAUDIO_FAIL("SDL_GetAudioStreamDevice()");

	#undef SDLAUDIO_FAIL

	// We're now ready to feed audio data to SDL!
	AllocateOutputBuffers();
	SDL_ResumeAudioStreamDevice( m_stream );

	// dimhotepus: Dropped VideoSoundDeviceOperation::SET_SDL_PARAMS as not used.
}

//-----------------------------------------------------------------------------
// Closes the windows wave out device
//-----------------------------------------------------------------------------
void CAudioDeviceSDLAudio::CloseWaveOut() 
{ 
	// none of these SDL_* functions are available to call if this is false.
	if (m_stream)
	{
		SDL_DestroyAudioStream(m_stream);
		m_stream = nullptr;
	}
	m_devId = 0;
	// dimhotepus: Unbalanced quit dropped a reference somebody else (video, Bink) may hold.
	if (m_bInitedSdlAudio)
	{
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		m_bInitedSdlAudio = false;
	}
	FreeOutputBuffers();
}

//-----------------------------------------------------------------------------
// Allocate output buffers
//-----------------------------------------------------------------------------
void CAudioDeviceSDLAudio::AllocateOutputBuffers()
{
	// Allocate and lock memory for the waveform data.  
	constexpr int nBufferSize = WAV_BUFFER_SIZE * WAV_BUFFERS;
	m_pBuffer = new uint8_t[nBufferSize];
	memset(m_pBuffer, '\0', nBufferSize);
	m_pScratch = new uint8_t[nBufferSize];
	memset(m_pScratch, '\0', nBufferSize);
	m_readPos = 0;
	m_partialWrite = 0;
	m_deviceSampleCount = nBufferSize / DeviceSampleBytes();
}


//-----------------------------------------------------------------------------
// Free output buffers
//-----------------------------------------------------------------------------
void CAudioDeviceSDLAudio::FreeOutputBuffers()
{
	delete[] m_pBuffer;
	m_pBuffer = NULL;
	delete[] m_pScratch;
	m_pScratch = NULL;
}


//-----------------------------------------------------------------------------
// Mixing setup
//-----------------------------------------------------------------------------
int CAudioDeviceSDLAudio::PaintBegin( float mixAheadTime, int soundtime, int paintedtime )
{
	//  soundtime - total samples that have been played out to hardware at dmaspeed
	//  paintedtime - total samples that have been mixed at speed
	//  endtime - target for samples in mixahead buffer at speed
	unsigned int endtime = soundtime + mixAheadTime * DeviceDmaSpeed();
	
	int samps = DeviceSampleCount() >> (DeviceChannels()-1);

	if ((int)(endtime - soundtime) > samps)
		endtime = soundtime + samps;

	if ((endtime - paintedtime) & 0x3)
	{
		// The difference between endtime and painted time should align on 
		// boundaries of 4 samples.  This is important when upsampling from 11khz -> 44khz.
		endtime -= (endtime - paintedtime) & 0x3;
	}

	return endtime;
}

void CAudioDeviceSDLAudio::AudioCallbackEntry(void *userdata, SDL_AudioStream *stream, int additional_amount, int total_amount)
{
	// dimhotepus: additional_amount is in bytes.
	((CAudioDeviceSDLAudio *) userdata)->AudioCallback(stream, additional_amount);
}

void CAudioDeviceSDLAudio::AudioCallback(SDL_AudioStream *pStream, int numBytes)
{
	if (!m_stream || !m_pBuffer || !m_pScratch)
	{
		debugsdl("SDLAUDIO: uhoh, no audio device!\n");
		return;  // can this even happen?
	}

	// dimhotepus: SDL3 reports additional_amount in BYTES, not sample frames.
	const int frameSize = SDL_AUDIO_FRAMESIZE( m_spec );
	if (frameSize <= 0 || numBytes <= 0)
		return;

	// Only whole frames.
	int len = numBytes - (numBytes % frameSize);

	constexpr int nRingSize = WAV_BUFFERS * WAV_BUFFER_SIZE;

	while (len > 0)
	{
		// dimhotepus: SDL may ask for more than the staging buffer (same size as ring) holds, that
		// overflowed m_pScratch in release builds (Assert only). Feed SDL in chunks that fit.
		const int chunkLen = (len < nRingSize) ? len : nRingSize;
		const int totalWriteable = chunkLen;
#if defined( BINK_VIDEO ) && defined( LINUX )
		Uint8 *stream_orig = m_pScratch;
#endif
		debugsdl("SDLAUDIO: writable size is %d.\n", totalWriteable);

		int remaining = chunkLen;
		int nStaged = 0;
		while (remaining > 0)
		{
			// spaceAvailable == bytes before we overrun the end of the ring buffer.
			const int spaceAvailable = nRingSize - m_readPos;
			const int writeLen = (remaining < spaceAvailable) ? remaining : spaceAvailable;

			memcpy( m_pScratch + nStaged, m_pBuffer + m_readPos, writeLen );
			nStaged += writeLen;
			remaining -= writeLen;

			// dimhotepus: Wrap right away, a read position equal to ring size was out of range.
			m_readPos += writeLen;
			if (m_readPos >= nRingSize)
				m_readPos = 0;
		}

#if defined( BINK_VIDEO ) && defined( LINUX )
		// Mix in Bink movie audio if that stuff is playing.
		if ( g_pVideo != NULL)
		{
			g_pVideo->SoundDeviceCommand( VideoSoundDeviceOperation::SDLMIXER_CALLBACK, (void *)stream_orig, (void *)&totalWriteable );
		}
#endif

		if ( !SDL_PutAudioStreamData( pStream, m_pScratch, nStaged ) )
			debugsdl("SDLAUDIO: SDL_PutAudioStreamData() failed: %s\n", SDL_GetError());

		// Translate between bytes written and buffers written.
		m_partialWrite += totalWriteable;
		m_buffersSent += m_partialWrite / WAV_BUFFER_SIZE;
		m_partialWrite %= WAV_BUFFER_SIZE;

		len -= chunkLen;
	}
}


//-----------------------------------------------------------------------------
// Actually performs the mixing
//-----------------------------------------------------------------------------
void CAudioDeviceSDLAudio::PaintEnd()
{
	debugsdl("SDLAUDIO: PaintEnd...\n");

#if 0  // !!! FIXME: this is the 1.3 headers, but not implemented yet in SDL.
	if (SDL_AudioDeviceConnected(m_devId) != 1)
	{
		debugsdl("SDLAUDIO: Audio device was disconnected!\n");
		Shutdown();
	}
#endif
}

int CAudioDeviceSDLAudio::GetOutputPosition()
{
	return (m_readPos >> SAMPLE_16BIT_SHIFT)/DeviceChannels();
}


//-----------------------------------------------------------------------------
// Pausing
//-----------------------------------------------------------------------------
void CAudioDeviceSDLAudio::Pause()
{
	m_pauseCount++;
	if (m_pauseCount == 1)
	{
		debugsdl("SDLAUDIO: PAUSE\n");
		SDL_PauseAudioStreamDevice(m_stream);
	}
}


void CAudioDeviceSDLAudio::UnPause()
{
	if ( m_pauseCount > 0 )
	{
		m_pauseCount--;
		if (m_pauseCount == 0)
		{
			debugsdl("SDLAUDIO: UNPAUSE\n");
			SDL_ResumeAudioStreamDevice(m_stream);
		}
	}
}

bool CAudioDeviceSDLAudio::IsActive()
{
	return ( m_pauseCount == 0 );
}

float CAudioDeviceSDLAudio::MixDryVolume()
{
	return 0;
}


bool CAudioDeviceSDLAudio::Should3DMix()
{
	return false;
}


void CAudioDeviceSDLAudio::ClearBuffer()
{
	if ( !m_pBuffer )
		return;

	Q_memset(m_pBuffer, 0, DeviceSampleCount() * DeviceSampleBytes() );
}


void CAudioDeviceSDLAudio::MixBegin( int sampleCount )
{
	MIX_ClearAllPaintBuffers( sampleCount, false );
}


void CAudioDeviceSDLAudio::MixUpsample( int sampleCount, int filtertype )
{
	paintbuffer_t *ppaint = MIX_GetCurrentPaintbufferPtr();
	int ifilter = ppaint->ifilter;
	
	Assert (ifilter < CPAINTFILTERS);

	S_MixBufferUpsample2x( sampleCount, ppaint->pbuf, &(ppaint->fltmem[ifilter][0]), CPAINTFILTERMEM, filtertype );

	ppaint->ifilter++;
}

void CAudioDeviceSDLAudio::Mix8Mono( channel_t *pChannel, char *pData, int outputOffset, int inputOffset, fixedint rateScaleFix, int outCount, int timecompress )
{
	int volume[CCHANVOLUMES];
	paintbuffer_t *ppaint = MIX_GetCurrentPaintbufferPtr();

	if (!MIX_ScaleChannelVolume( ppaint, pChannel, volume, 1))
		return;

	Mix8MonoWavtype( pChannel, ppaint->pbuf + outputOffset, volume, (byte *)pData, inputOffset, rateScaleFix, outCount );
}


void CAudioDeviceSDLAudio::Mix8Stereo( channel_t *pChannel, char *pData, int outputOffset, int inputOffset, fixedint rateScaleFix, int outCount, int timecompress )
{
	int volume[CCHANVOLUMES];
	paintbuffer_t *ppaint = MIX_GetCurrentPaintbufferPtr();

	if (!MIX_ScaleChannelVolume( ppaint, pChannel, volume, 2 ))
		return;

	Mix8StereoWavtype( pChannel, ppaint->pbuf + outputOffset, volume, (byte *)pData, inputOffset, rateScaleFix, outCount );
}


void CAudioDeviceSDLAudio::Mix16Mono( channel_t *pChannel, short *pData, int outputOffset, int inputOffset, fixedint rateScaleFix, int outCount, int timecompress )
{
	int volume[CCHANVOLUMES];
	paintbuffer_t *ppaint = MIX_GetCurrentPaintbufferPtr();

	if (!MIX_ScaleChannelVolume( ppaint, pChannel, volume, 1 ))
		return;

	Mix16MonoWavtype( pChannel, ppaint->pbuf + outputOffset, volume, pData, inputOffset, rateScaleFix, outCount );
}


void CAudioDeviceSDLAudio::Mix16Stereo( channel_t *pChannel, short *pData, int outputOffset, int inputOffset, fixedint rateScaleFix, int outCount, int timecompress )
{
	int volume[CCHANVOLUMES];
	paintbuffer_t *ppaint = MIX_GetCurrentPaintbufferPtr();

	if (!MIX_ScaleChannelVolume( ppaint, pChannel, volume, 2 ))
		return;

	Mix16StereoWavtype( pChannel, ppaint->pbuf + outputOffset, volume, pData, inputOffset, rateScaleFix, outCount );
}


void CAudioDeviceSDLAudio::ChannelReset( int entnum, int channelIndex, float distanceMod )
{
}


void CAudioDeviceSDLAudio::TransferSamples( int end )
{
	int		lpaintedtime = g_paintedtime;
	int		endtime = end;
	
	// resumes playback...

	if ( m_pBuffer )
	{
		S_TransferStereo16( m_pBuffer, PAINTBUFFER, lpaintedtime, endtime );
	}
}

void CAudioDeviceSDLAudio::SpatializeChannel( int volume[CCHANVOLUMES/2], int master_vol, const Vector& sourceDir, float gain, float mono )
{
	VPROF("CAudioDeviceSDLAudio::SpatializeChannel");
	S_SpatializeChannel( volume, master_vol, &sourceDir, gain, mono );
}

void CAudioDeviceSDLAudio::StopAllSounds()
{
}


void CAudioDeviceSDLAudio::ApplyDSPEffects( int idsp, portable_samplepair_t *pbuffront, portable_samplepair_t *pbufrear, portable_samplepair_t *pbufcenter, int samplecount )
{
	//SX_RoomFX( endtime, filter, timefx );
	DSP_Process( idsp, pbuffront, pbufrear, pbufcenter, samplecount );
}

#endif // !DEDICATED


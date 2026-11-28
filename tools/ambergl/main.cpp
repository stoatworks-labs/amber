/**
	ambergl -- the plugin class, in a real GL context, with no Resolume.

	Resolume's GUI must not be driven with synthesized input in this fleet: two
	clicks on its custom-drawn UI simply do not register, and synthesized
	keystrokes reach the composition as clip triggers, which has modified a live
	project before. So everything that can be proven without a host is proven
	here.

	This exists in addition to `oxbow probe/selftest` because oxbow's `--set`
	routes every assignment through `setParamFloat`, including `FF_TYPE_FILE`
	ones. amber's whole job is behind a file parameter, so oxbow can load and
	enumerate the plugin -- which is genuinely useful and is how the registration
	was confirmed -- but it cannot hand it a movie. (That limitation also stops
	oxbow testing cartridge's Core/Content parameters, and is worth reporting
	upstream.)

	What it checks:
	  - the plugin constructs, InitGL succeeds, DeInitGL cleans up
	  - a movie set through SetTextParameter actually loads and renders
	  - the picture is not blank, and it CHANGES over time
	  - the double-render guard holds at the plugin level: rendering the same
	    host instant twice must produce the same picture
	  - both aspect branches of the scaling code, since a sign error in the
	    letterbox arithmetic is invisible at one aspect ratio
	  - a repeat of one host instant renders nothing

	`--alpha` runs a separate set against two fixtures from make_fixtures.py:
	the output is straight colour (Resolume reads a source's pixels as
	straight), a scaled soft edge over transparency keeps its colour, a host's
	blend state neither changes the picture nor is left changed, renders follow
	the movie's frame rate rather than the host's, and an opaque frame is what
	0.1.3 drew. `--alpha-negative` runs the same checks against 0.1.3's drawing
	and must fail.

	Usage: ambergl <file.swf> [--size WxH] [--frames N] [--out PREFIX]
	       ambergl --alpha | --alpha-negative <half-alpha.swf> <shape.swf>
*/

#include "Plugin.h"

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace
{

CGLContextObj MakeContext()
{
	const CGLPixelFormatAttribute accelerated[] = {
		kCGLPFAOpenGLProfile, CGLPixelFormatAttribute( kCGLOGLPVersion_GL4_Core ),
		kCGLPFAAccelerated,
		kCGLPFAColorSize, CGLPixelFormatAttribute( 24 ),
		kCGLPFAAlphaSize, CGLPixelFormatAttribute( 8 ),
		CGLPixelFormatAttribute( 0 )
	};
	const CGLPixelFormatAttribute software[] = {
		kCGLPFAOpenGLProfile, CGLPixelFormatAttribute( kCGLOGLPVersion_GL4_Core ),
		kCGLPFAColorSize, CGLPixelFormatAttribute( 24 ),
		kCGLPFAAlphaSize, CGLPixelFormatAttribute( 8 ),
		CGLPixelFormatAttribute( 0 )
	};

	CGLPixelFormatObj format = nullptr;
	GLint count              = 0;
	if( CGLChoosePixelFormat( accelerated, &format, &count ) != kCGLNoError || format == nullptr )
		CGLChoosePixelFormat( software, &format, &count );
	if( format == nullptr )
		return nullptr;

	CGLContextObj context = nullptr;
	CGLCreateContext( format, nullptr, &context );
	CGLDestroyPixelFormat( format );
	if( context )
		CGLSetCurrentContext( context );
	return context;
}

struct Target
{
	GLuint fbo     = 0;
	GLuint texture = 0;
	int width      = 0;
	int height     = 0;

	bool Create( int w, int h )
	{
		width  = w;
		height = h;
		glGenTextures( 1, &texture );
		glBindTexture( GL_TEXTURE_2D, texture );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );

		glGenFramebuffers( 1, &fbo );
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0 );
		return glCheckFramebufferStatus( GL_FRAMEBUFFER ) == GL_FRAMEBUFFER_COMPLETE;
	}

	void Destroy()
	{
		if( fbo )     glDeleteFramebuffers( 1, &fbo );
		if( texture ) glDeleteTextures( 1, &texture );
	}
};

std::vector< unsigned char > ReadBack( const Target& target )
{
	std::vector< unsigned char > pixels( static_cast< size_t >( target.width ) * target.height * 4 );
	glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
	glReadPixels( 0, 0, target.width, target.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
	return pixels;
}

/// Fraction of pixels with any alpha at all.
double LitFraction( const std::vector< unsigned char >& pixels )
{
	size_t lit = 0;
	for( size_t i = 3; i < pixels.size(); i += 4 )
		if( pixels[ i ] != 0 )
			++lit;
	return pixels.empty() ? 0.0 : static_cast< double >( lit ) / ( pixels.size() / 4 );
}

/// Netpbm PAM rather than PPM, because PPM has no alpha channel and alpha is
/// the whole point of the Transparent parameter. ffmpeg reads PAM directly.
void WritePAM( const std::string& path, const std::vector< unsigned char >& pixels, int w, int h )
{
	FILE* file = std::fopen( path.c_str(), "wb" );
	if( !file )
		return;
	std::fprintf( file,
	              "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\n"
	              "TUPLTYPE RGB_ALPHA\nENDHDR\n",
	              w, h );
	// glReadPixels gives bottom-up; PAM, like PPM, is top-down.
	for( int y = h - 1; y >= 0; --y )
		std::fwrite( pixels.data() + static_cast< size_t >( y ) * w * 4, 1, w * 4, file );
	std::fclose( file );
}

/// Fraction of pixels that are fully transparent.
double ClearFraction( const std::vector< unsigned char >& pixels )
{
	size_t clear = 0;
	for( size_t i = 3; i < pixels.size(); i += 4 )
		if( pixels[ i ] == 0 )
			++clear;
	return pixels.empty() ? 0.0 : static_cast< double >( clear ) / ( pixels.size() / 4 );
}

/// Find a parameter by NAME rather than by index.
///
/// Hardcoding indices is exactly what broke this harness once: inserting a
/// Transparent parameter ahead of About shifted About from 6 to 7 and the
/// About check started failing for a reason that had nothing to do with About.
/// The names are the stable contract; the numbers are not.
int ParamIndex( amber::AmberPlugin& plugin, const char* name )
{
	const unsigned int count = plugin.GetNumParams();
	for( unsigned int index = 0; index < count; ++index )
	{
		const char* candidate = plugin.GetParamName( index );
		if( candidate != nullptr && std::strcmp( candidate, name ) == 0 )
			return static_cast< int >( index );
	}
	return -1;
}

int failures = 0;

void Check( bool condition, const char* what )
{
	std::printf( "  %-56s %s\n", what, condition ? "ok" : "FAIL" );
	if( !condition )
		++failures;
}

/// Render `frames` frames, stepping the host clock, and report what happened.
struct RunResult
{
	int nonBlank = 0;
	int changed  = 0;
	std::vector< unsigned char > last;
};

RunResult Run( amber::AmberPlugin& plugin, Target& target, int frames, double startTime,
               const std::string& dumpPrefix, int dumpEvery = 20 )
{
	RunResult result;
	std::vector< unsigned char > previous;

	for( int frame = 0; frame < frames; ++frame )
	{
		glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
		glViewport( 0, 0, target.width, target.height );
		glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
		glClear( GL_COLOR_BUFFER_BIT );

		// A host advances its clock between frames; 1/60s is a normal output rate
		// and deliberately not the movie's own, so the accumulator is exercised.
		plugin.SetClockScaleForTest( 1.0 );  // seconds, said out loud rather than inferred
		plugin.SetTime( startTime + frame / 60.0 );

		ProcessOpenGLStruct gl = {};
		gl.numInputTextures    = 0;
		gl.inputTextures       = nullptr;
		gl.HostFBO             = target.fbo;
		plugin.ProcessOpenGL( &gl );

		std::vector< unsigned char > pixels = ReadBack( target );
		if( LitFraction( pixels ) > 0.01 )
			++result.nonBlank;
		if( !previous.empty() && pixels != previous )
			++result.changed;

		// Every 20th frame by default -- enough to eyeball a run without writing
		// a gigabyte. `--every 1` dumps the lot, which is what rendering video
		// footage out of the plugin needs.
		if( !dumpPrefix.empty() && dumpEvery > 0 && frame % dumpEvery == 0 )
		{
			char name[ 512 ];
			std::snprintf( name, sizeof( name ), "%s%04d.pam", dumpPrefix.c_str(), frame );
			WritePAM( name, pixels, target.width, target.height );
		}

		previous = pixels;
	}

	result.last = previous;
	return result;
}

struct Px
{
	int r, g, b, a;
};

/// A pixel by its position from the TOP left, as an image viewer counts.
Px At( const std::vector< unsigned char >& pixels, const Target& target, int x, int yFromTop )
{
	const size_t i = ( static_cast< size_t >( target.height - 1 - yFromTop ) * target.width + x ) * 4;
	return { pixels[ i ], pixels[ i + 1 ], pixels[ i + 2 ], pixels[ i + 3 ] };
}

bool Near( Px p, int r, int g, int b, int a, int tolerance = 1 )
{
	return std::abs( p.r - r ) <= tolerance && std::abs( p.g - g ) <= tolerance &&
	       std::abs( p.b - b ) <= tolerance && std::abs( p.a - a ) <= tolerance;
}

/// One host frame at `seconds`, into a target cleared to transparent black.
std::vector< unsigned char > Frame( amber::AmberPlugin& plugin, Target& target, double seconds )
{
	glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
	glViewport( 0, 0, target.width, target.height );
	glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	glClear( GL_COLOR_BUFFER_BIT );
	plugin.SetClockScaleForTest( 1.0 );
	plugin.SetTime( seconds );
	ProcessOpenGLStruct gl = {};
	gl.HostFBO             = target.fbo;
	plugin.ProcessOpenGL( &gl );
	return ReadBack( target );
}

std::unique_ptr< amber::AmberPlugin > OpenAt( const std::string& movie, const Target& target,
                                              bool legacy, bool transparent )
{
	auto plugin                 = std::make_unique< amber::AmberPlugin >();
	FFGLViewportStruct viewport = { 0, 0, static_cast< FFUInt32 >( target.width ),
		                            static_cast< FFUInt32 >( target.height ) };
	if( plugin->InitGL( &viewport ) != FF_SUCCESS )
		return nullptr;
	plugin->SetTextParameter( ParamIndex( *plugin, "Movie" ), movie.c_str() );
	plugin->SetFloatParameter( ParamIndex( *plugin, "Transparent" ), transparent ? 1.0f : 0.0f );
	plugin->SetLegacyOutputForTest( legacy );
	return plugin;
}

/// Play the first fifth of a second: Ruffle's stage is empty until the first
/// movie frame has run.
std::vector< unsigned char > Settle( amber::AmberPlugin& plugin, Target& target )
{
	std::vector< unsigned char > last;
	for( int frame = 0; frame <= 12; ++frame )
		last = Frame( plugin, target, frame / 60.0 );
	return last;
}

int MaxDifference( const std::vector< unsigned char >& a, const std::vector< unsigned char >& b )
{
	int worst = a.size() == b.size() ? 0 : 255;
	for( size_t i = 0; i < a.size() && i < b.size(); ++i )
		worst = std::max( worst, std::abs( int( a[ i ] ) - int( b[ i ] ) ) );
	return worst;
}

/// The `--alpha` set. `half` is white at 50% over the left half of a 400x300
/// stage and red at 25% over the right; `shape` is opaque green over the
/// top-left quarter of a 400x300 stage, nothing elsewhere.
int AlphaChecks( const std::string& half, const std::string& shape, bool legacy )
{
	std::printf( "\nalpha%s\n", legacy ? " -- against 0.1.3's drawing, which must fail" : "" );

	Target exact;
	exact.Create( 400, 300 );
	{
		auto plugin = OpenAt( half, exact, legacy, true );
		Check( plugin != nullptr, "InitGL succeeds at 400x300" );
		if( plugin == nullptr )
			return 1;

		std::vector< unsigned char > frame = Settle( *plugin, exact );
		const Px left  = At( frame, exact, 100, 150 );
		const Px right = At( frame, exact, 300, 150 );
		std::printf( "  white at 50%%: %d %d %d %d    red at 25%%: %d %d %d %d\n",
		             left.r, left.g, left.b, left.a, right.r, right.g, right.b, right.a );
		Check( Near( left, 255, 255, 255, 128 ), "white at 50% comes out straight: 255 at alpha 128" );
		Check( Near( right, 255, 0, 0, 64 ), "red at 25% comes out straight: 255 at alpha 64" );

		// A host that left SRC_ALPHA blending on must not get the alpha
		// multiplied in a second time, and must get its state back.
		glEnable( GL_BLEND );
		glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		frame                 = Frame( *plugin, exact, 13 / 60.0 );
		const GLboolean on    = glIsEnabled( GL_BLEND );
		GLint source = 0, destination = 0;
		glGetIntegerv( GL_BLEND_SRC_RGB, &source );
		glGetIntegerv( GL_BLEND_DST_RGB, &destination );
		glDisable( GL_BLEND );
		glBlendFunc( GL_ONE, GL_ZERO );
		Check( Near( At( frame, exact, 100, 150 ), 255, 255, 255, 128 ),
		       "a host's SRC_ALPHA blending doesn't multiply it in again" );
		Check( on == GL_TRUE && source == GL_SRC_ALPHA && destination == GL_ONE_MINUS_SRC_ALPHA,
		       "the host's blend state is put back" );

		// Rendering is the expensive part: Ruffle draws, the frame comes back
		// across the bus and goes up again as a texture.
		Frame( *plugin, exact, 14 / 60.0 );
		const unsigned int before = plugin->RenderCountForTest();
		Frame( *plugin, exact, 14 / 60.0 );
		Frame( *plugin, exact, 14 / 60.0 );
		Check( plugin->RenderCountForTest() == before, "the host's repeats of one instant render nothing" );

		const unsigned int start = plugin->RenderCountForTest();
		for( int frame = 15; frame < 75; ++frame )
			Frame( *plugin, exact, frame / 60.0 );
		const unsigned int renders = plugin->RenderCountForTest() - start;
		std::printf( "  %u renders in 60 host frames of a 12 fps movie\n", renders );
		Check( renders >= 10 && renders <= 14, "renders follow the movie's frame rate, not the host's" );
		plugin->DeInitGL();
	}

	Target scaled;
	scaled.Create( 1280, 720 );
	{
		// The 4:3 stage fitted into 16:9 spans x 160..1120.
		auto plugin = OpenAt( half, scaled, legacy, true );
		const std::vector< unsigned char > frame = Settle( *plugin, scaled );
		Check( Near( At( frame, scaled, 400, 360 ), 255, 255, 255, 128 ) &&
		           Near( At( frame, scaled, 880, 360 ), 255, 0, 0, 64 ),
		       "scaled to 1280x720 it is still straight" );
		plugin->DeInitGL();
	}
	{
		auto plugin = OpenAt( shape, scaled, legacy, true );
		const std::vector< unsigned char > frame = Settle( *plugin, scaled );
		int soft = 0, fringed = 0;
		for( size_t i = 0; i < frame.size(); i += 4 )
		{
			if( frame[ i + 3 ] == 0 || frame[ i + 3 ] == 255 )
				continue;
			++soft;
			if( frame[ i ] > 2 || frame[ i + 1 ] < 253 || frame[ i + 2 ] > 2 )
				++fringed;
		}
		std::printf( "  scaled edge of the green quarter: %d soft pixels, %d darkened\n", soft, fringed );
		Check( soft > 0, "the scaled edge has soft pixels to test" );
		Check( fringed == 0, "every soft pixel is still full green: no dark fringe" );
		plugin->DeInitGL();
	}

	// With nothing transparent, the premultiply was a no-op, so 0.1.3's
	// picture is the right answer.
	for( Target* target : { &exact, &scaled } )
	{
		auto now  = OpenAt( half, *target, false, false );
		auto then = OpenAt( half, *target, true, false );
		const int worst = MaxDifference( Settle( *now, *target ), Settle( *then, *target ) );
		now->DeInitGL();
		then->DeInitGL();
		std::printf( "  opaque stage at %dx%d: at most %d level(s) from 0.1.3\n", target->width, target->height, worst );
		Check( target == &exact ? worst == 0 : worst <= 2,
		       target == &exact ? "an opaque frame is 0.1.3's exactly at 1:1"
		                        : "and within 2 levels scaled" );
	}

	exact.Destroy();
	scaled.Destroy();
	return 0;
}

}  // namespace

int main( int argc, char** argv )
{
	if( argc < 2 )
	{
		std::fprintf( stderr, "usage: ambergl <file.swf> [--size WxH] [--frames N] [--out PREFIX]\n"
		                      "       ambergl --alpha | --alpha-negative <half-alpha.swf> <shape.swf>\n" );
		return 2;
	}

	const bool alpha         = std::strcmp( argv[ 1 ], "--alpha" ) == 0;
	const bool alphaNegative = std::strcmp( argv[ 1 ], "--alpha-negative" ) == 0;
	if( alpha || alphaNegative )
	{
		if( argc < 4 )
		{
			std::fprintf( stderr, "usage: ambergl %s <half-alpha.swf> <shape.swf>\n", argv[ 1 ] );
			return 2;
		}
		CGLContextObj context = MakeContext();
		if( context == nullptr )
		{
			std::fprintf( stderr, "ambergl: could not create a GL context\n" );
			return 1;
		}
		std::printf( "gl: %s\n", glGetString( GL_VERSION ) );
		AlphaChecks( argv[ 2 ], argv[ 3 ], alphaNegative );
		const GLenum error = glGetError();
		Check( error == GL_NO_ERROR, "no GL error was left behind" );
		CGLSetCurrentContext( nullptr );
		CGLDestroyContext( context );
		std::printf( "\nambergl: %s (%d check(s) failed)\n", failures == 0 ? "OK" : "FAIL", failures );
		return failures == 0 ? 0 : 1;
	}

	const std::string movie = argv[ 1 ];
	// Video rendering needs to drive the same parameters an operator would.
	int transparent = -1;   // -1 = leave at the plugin default
	int scaling     = -1;
	float speed     = -1.0f;
	int width               = 1280;
	int height              = 720;
	int frames              = 120;
	int dumpEvery           = 20;
	std::string dumpPrefix;

	for( int i = 2; i < argc; ++i )
	{
		if( std::strcmp( argv[ i ], "--size" ) == 0 && i + 1 < argc )
			std::sscanf( argv[ ++i ], "%dx%d", &width, &height );
		else if( std::strcmp( argv[ i ], "--frames" ) == 0 && i + 1 < argc )
			frames = std::atoi( argv[ ++i ] );
		else if( std::strcmp( argv[ i ], "--out" ) == 0 && i + 1 < argc )
			dumpPrefix = argv[ ++i ];
		else if( std::strcmp( argv[ i ], "--every" ) == 0 && i + 1 < argc )
			dumpEvery = std::atoi( argv[ ++i ] );
		else if( std::strcmp( argv[ i ], "--transparent" ) == 0 )
			transparent = true;
		else if( std::strcmp( argv[ i ], "--opaque" ) == 0 )
			transparent = false;
		else if( std::strcmp( argv[ i ], "--scaling" ) == 0 && i + 1 < argc )
			scaling = std::atoi( argv[ ++i ] );
		else if( std::strcmp( argv[ i ], "--speed" ) == 0 && i + 1 < argc )
			speed = static_cast< float >( std::atof( argv[ ++i ] ) );
	}

	CGLContextObj context = MakeContext();
	if( context == nullptr )
	{
		std::fprintf( stderr, "ambergl: could not create a GL context\n" );
		return 1;
	}
	std::printf( "gl: %s\n", glGetString( GL_VERSION ) );

	Target target;
	if( !target.Create( width, height ) )
	{
		std::fprintf( stderr, "ambergl: incomplete framebuffer\n" );
		return 1;
	}

	std::printf( "\nplugin lifecycle\n" );
	{
		amber::AmberPlugin plugin;
		FFGLViewportStruct viewport = { 0, 0, static_cast< FFUInt32 >( width ),
		                                static_cast< FFUInt32 >( height ) };
		Check( plugin.InitGL( &viewport ) == FF_SUCCESS, "InitGL succeeds" );

		const int movieParam = ParamIndex( plugin, "Movie" );
		const int aboutParam = ParamIndex( plugin, "About" );
		Check( movieParam >= 0 && aboutParam >= 0, "Movie and About parameters exist" );

		// The file parameter is the whole point, and is the one thing oxbow
		// cannot set.
		Check( movieParam >= 0 &&
		       plugin.SetTextParameter( movieParam, movie.c_str() ) == FF_SUCCESS,
		       "SetTextParameter accepts the movie path" );
		// The About line is display only and MUST still succeed, or the SDK's
		// instantiateGL deletes every fresh instance in a real host.
		Check( aboutParam >= 0 &&
		       plugin.SetTextParameter( aboutParam, "" ) == FF_SUCCESS,
		       "SetTextParameter succeeds for the display-only About line" );

		std::printf( "\nplayback at %dx%d\n", width, height );
		if( transparent >= 0 )
		{
			const int index = ParamIndex( plugin, "Transparent" );
			if( index >= 0 ) plugin.SetFloatParameter( index, transparent ? 1.0f : 0.0f );
		}
		if( scaling >= 0 )
		{
			const int index = ParamIndex( plugin, "Scaling" );
			if( index >= 0 ) plugin.SetFloatParameter( index, static_cast< float >( scaling ) );
		}
		if( speed >= 0.0f )
		{
			const int index = ParamIndex( plugin, "Speed" );
			if( index >= 0 ) plugin.SetFloatParameter( index, speed );
		}

		RunResult run = Run( plugin, target, frames, 0.0, dumpPrefix, dumpEvery );
		std::printf( "  %d of %d frames non-blank, %d changed, %u render(s)\n", run.nonBlank, frames,
		             run.changed, plugin.RenderCountForTest() );
		Check( run.nonBlank > frames / 2, "most frames carry a picture" );
		Check( run.changed > frames / 4, "the picture changes over time" );

		// --- double-render guard -------------------------------------------
		// Render the same host instant twice. A stateful player that stepped on
		// every render would run at double speed whenever Resolume's preview
		// monitor is open -- a bug that depends on the shape of the operator's
		// screen.
		std::printf( "\ndouble-render guard\n" );
		const double frozen = 99.0;
		plugin.SetClockScaleForTest( 1.0 );  // seconds, said out loud rather than inferred
		plugin.SetTime( frozen );
		ProcessOpenGLStruct gl = {};
		gl.HostFBO             = target.fbo;

		glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
		glViewport( 0, 0, target.width, target.height );
		plugin.ProcessOpenGL( &gl );
		const std::vector< unsigned char > once = ReadBack( target );

		plugin.SetTime( frozen );  // same instant again
		glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
		plugin.ProcessOpenGL( &gl );
		const std::vector< unsigned char > twice = ReadBack( target );

		Check( once == twice, "re-rendering the same host instant does not advance" );

		const unsigned int rendersBefore = plugin.RenderCountForTest();
		plugin.SetTime( frozen );
		glBindFramebuffer( GL_FRAMEBUFFER, target.fbo );
		plugin.ProcessOpenGL( &gl );
		Check( plugin.RenderCountForTest() == rendersBefore,
		       "and renders nothing: the last frame is reused" );

		// --- transparency ---------------------------------------------------
		// Transparent defaults on, and Fit letterboxes a 550x400 stage into a
		// 16:9 output, so there must be clear pixels in the bars regardless of
		// what the content draws. Turning it off must make the whole frame
		// opaque -- content permitting.
		std::printf( "\ntransparency\n" );
		std::printf( "  transparent: %.1f%% of the frame is clear\n",
		             100.0 * ClearFraction( once ) );
		Check( ClearFraction( once ) > 0.01,
		       "a transparent stage leaves clear pixels" );

		Check( plugin.DeInitGL() == FF_SUCCESS, "DeInitGL succeeds" );
	}

	// --- the other aspect branch --------------------------------------------
	// A sign error in the letterbox arithmetic is invisible at one aspect ratio
	// only; cartridge found exactly that bug this way.
	std::printf( "\nthe other aspect branch (720x720)\n" );
	{
		target.Destroy();
		Target square;
		square.Create( 720, 720 );

		amber::AmberPlugin plugin;
		FFGLViewportStruct viewport = { 0, 0, 720, 720 };
		plugin.InitGL( &viewport );
		plugin.SetTextParameter( ParamIndex( plugin, "Movie" ), movie.c_str() );

		RunResult run = Run( plugin, square, 30, 0.0, "" );
		std::printf( "  %d of 30 frames non-blank, %d changed\n", run.nonBlank, run.changed );
		Check( run.nonBlank > 15, "square output still carries a picture" );

		plugin.DeInitGL();
		square.Destroy();
	}

	const GLenum error = glGetError();
	std::printf( "\ngl error: 0x%x\n", error );
	Check( error == GL_NO_ERROR, "no GL error was left behind" );

	CGLSetCurrentContext( nullptr );
	CGLDestroyContext( context );

	std::printf( "\nambergl: %s\n", failures == 0 ? "OK" : "FAIL" );
	return failures == 0 ? 0 : 1;
}

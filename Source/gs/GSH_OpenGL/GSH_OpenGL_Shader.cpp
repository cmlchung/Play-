#include "GSH_OpenGL.h"
#include <assert.h>
#include <sstream>

#ifdef GLES_COMPATIBILITY
#define GLSL_VERSION "#version 300 es"
#else
#define GLSL_VERSION "#version 150"
#endif

static const char* s_andFunction =
    "float and(int a, int b)\r\n"
    "{\r\n"
    "	return float(a & b);\r\n"
    "}\r\n";

static const char* s_orFunction =
    "float or(int a, int b)\r\n"
    "{\r\n"
    "	return float(a | b);\r\n"
    "}\r\n";

Framework::OpenGl::ProgramPtr CGSH_OpenGL::GenerateShader(const SHADERCAPS& caps)
{
	auto vertexShader = GenerateVertexShader(caps);
	auto fragmentShader = GenerateFragmentShader(caps);

	auto result = std::make_shared<Framework::OpenGl::CProgram>();

	result->AttachShader(vertexShader);
	result->AttachShader(fragmentShader);

	glBindAttribLocation(*result, static_cast<GLuint>(PRIM_VERTEX_ATTRIB::POSITION), "a_position");
	glBindAttribLocation(*result, static_cast<GLuint>(PRIM_VERTEX_ATTRIB::DEPTH), "a_depth");
	glBindAttribLocation(*result, static_cast<GLuint>(PRIM_VERTEX_ATTRIB::COLOR), "a_color");
	glBindAttribLocation(*result, static_cast<GLuint>(PRIM_VERTEX_ATTRIB::TEXCOORD), "a_texCoord");
	glBindAttribLocation(*result, static_cast<GLuint>(PRIM_VERTEX_ATTRIB::FOG), "a_fog");

#ifdef USE_DUALSOURCE_BLENDING
	glBindFragDataLocationIndexed(*result, 0, 0, "fragColor");
	glBindFragDataLocationIndexed(*result, 0, 1, "blendColor");
#endif

	FRAMEWORK_MAYBE_UNUSED bool linkResult = result->Link();
	assert(linkResult);

	CHECKGLERROR();

	return result;
}

Framework::OpenGl::CShader CGSH_OpenGL::GenerateVertexShader(const SHADERCAPS& caps)
{
	bool alphaTestCanDiscardDepth = (caps.hasAlphaTest) && ((caps.alphaFailMethod == ALPHA_TEST_FAIL_FBONLY) || (caps.alphaFailMethod == ALPHA_TEST_FAIL_RGBONLY));
	bool useFramebufferFetchDepth = alphaTestCanDiscardDepth && m_hasFramebufferFetchDepthExtension;
	bool useVertexDepth = !useFramebufferFetchDepth && m_hasClipControl;
	bool hasRegionClamp = (caps.texClampS >= TEXTURE_CLAMP_MODE_REGION_CLAMP) || (caps.texClampT >= TEXTURE_CLAMP_MODE_REGION_CLAMP);
	bool useTextureGather = m_hasTextureGather && caps.isIndexedTextureSource() && caps.texBilinearFilter && !hasRegionClamp;

	std::stringstream shaderBuilder;
#ifdef GLES_COMPATIBILITY
	shaderBuilder << (useTextureGather ? "#version 310 es" : GLSL_VERSION) << std::endl;
#else
	shaderBuilder << (useTextureGather ? "#version 400" : GLSL_VERSION) << std::endl;
#endif

	shaderBuilder << "layout(std140) uniform VertexParams" << std::endl;
	shaderBuilder << "{" << std::endl;
	shaderBuilder << "	mat4 g_projMatrix;" << std::endl;
	shaderBuilder << "	mat4 g_texMatrix;" << std::endl;
	shaderBuilder << "};" << std::endl;

	shaderBuilder << "in vec2 a_position;" << std::endl;
	shaderBuilder << "in uint a_depth;" << std::endl;
	shaderBuilder << "in vec4 a_color;" << std::endl;
	shaderBuilder << "in vec3 a_texCoord;" << std::endl;

	if(!useVertexDepth)
	{
		shaderBuilder << "out float v_depth;" << std::endl;
	}
	shaderBuilder << "out vec4 v_color;" << std::endl;
	shaderBuilder << "out vec3 v_texCoord;" << std::endl;
	if(caps.hasFog)
	{
		shaderBuilder << "in float a_fog;" << std::endl;
		shaderBuilder << "out float v_fog;" << std::endl;
	}

	shaderBuilder << "void main()" << std::endl;
	shaderBuilder << "{" << std::endl;
	shaderBuilder << "	vec4 texCoord = g_texMatrix * vec4(a_texCoord, 1);" << std::endl;
	shaderBuilder << "	float depth = float(a_depth) / 4294967296.0;" << std::endl;
	if(!useVertexDepth)
	{
		shaderBuilder << "	v_depth = depth;" << std::endl;
	}
	shaderBuilder << "	v_color = a_color;" << std::endl;
	shaderBuilder << "	v_texCoord = texCoord.xyz;" << std::endl;
	if(caps.hasFog)
	{
		shaderBuilder << "	v_fog = a_fog;" << std::endl;
	}
	if(useVertexDepth)
	{
		// GL_ZERO_TO_ONE clip control is active: depth maps directly to [0, 1] with full Reverse-Z precision.
		shaderBuilder << "	gl_Position = g_projMatrix * vec4(a_position, depth, 1.0);" << std::endl;
	}
	else
	{
		shaderBuilder << "	gl_Position = g_projMatrix * vec4(a_position, 0.0, 1.0);" << std::endl;
	}
	shaderBuilder << "}" << std::endl;

	auto shaderSource = shaderBuilder.str();

	Framework::OpenGl::CShader result(GL_VERTEX_SHADER);
	result.SetSource(shaderSource.c_str(), shaderSource.size());
	FRAMEWORK_MAYBE_UNUSED bool compilationResult = result.Compile();
	assert(compilationResult);

	CHECKGLERROR();

	return result;
}

Framework::OpenGl::CShader CGSH_OpenGL::GenerateFragmentShader(const SHADERCAPS& caps)
{
	bool alphaTestCanDiscardDepth = (caps.hasAlphaTest) && ((caps.alphaFailMethod == ALPHA_TEST_FAIL_FBONLY) || (caps.alphaFailMethod == ALPHA_TEST_FAIL_RGBONLY));
	bool alphaTestNeedsFramebufferFetch = (caps.hasAlphaTest) && (caps.alphaFailMethod != ALPHA_TEST_FAIL_KEEP);
	bool useFramebufferFetch = (caps.hasAlphaBlend || alphaTestNeedsFramebufferFetch || caps.hasDestAlphaTest) && m_hasFramebufferFetchExtension;
	bool useFramebufferFetchDepth = alphaTestCanDiscardDepth && m_hasFramebufferFetchDepthExtension;
	bool useVertexDepth = !useFramebufferFetchDepth && m_hasClipControl;
	bool hasRegionClamp = (caps.texClampS >= TEXTURE_CLAMP_MODE_REGION_CLAMP) || (caps.texClampT >= TEXTURE_CLAMP_MODE_REGION_CLAMP);
	bool useTextureGather = m_hasTextureGather && caps.isIndexedTextureSource() && caps.texBilinearFilter && !hasRegionClamp;

	std::stringstream shaderBuilder;
#ifdef GLES_COMPATIBILITY
	shaderBuilder << (useTextureGather ? "#version 310 es" : GLSL_VERSION) << std::endl;
#else
	shaderBuilder << (useTextureGather ? "#version 400" : GLSL_VERSION) << std::endl;
#endif

	if(useFramebufferFetch)
	{
		shaderBuilder << "#extension GL_EXT_shader_framebuffer_fetch : require" << std::endl;
	}
	if(useFramebufferFetchDepth)
	{
		shaderBuilder << "#extension GL_ARM_shader_framebuffer_fetch_depth_stencil : require" << std::endl;
	}

	shaderBuilder << "precision mediump float;" << std::endl;

	if(!useVertexDepth)
	{
		shaderBuilder << "in highp float v_depth;" << std::endl;
	}
	shaderBuilder << "in vec4 v_color;" << std::endl;
	shaderBuilder << "in highp vec3 v_texCoord;" << std::endl;
	if(caps.hasFog)
	{
		shaderBuilder << "in float v_fog;" << std::endl;
	}

	if(useFramebufferFetch)
	{
		shaderBuilder << "inout vec4 fragColor;" << std::endl;
	}
	else
	{
		shaderBuilder << "out vec4 fragColor;" << std::endl;
	}

#ifdef USE_DUALSOURCE_BLENDING
	shaderBuilder << "out vec4 blendColor;" << std::endl;
#endif

	shaderBuilder << "uniform sampler2D g_texture;" << std::endl;
	shaderBuilder << "uniform sampler2D g_palette;" << std::endl;

	shaderBuilder << "layout(std140) uniform FragmentParams" << std::endl;
	shaderBuilder << "{" << std::endl;
	shaderBuilder << "	highp vec2 g_textureSize;" << std::endl;
	shaderBuilder << "	highp vec2 g_texelSize;" << std::endl;
	shaderBuilder << "	highp vec2 g_clampMin;" << std::endl;
	shaderBuilder << "	highp vec2 g_clampMax;" << std::endl;
	shaderBuilder << "	float g_texA0;" << std::endl;
	shaderBuilder << "	float g_texA1;" << std::endl;
	shaderBuilder << "	uint g_alphaRef;" << std::endl;
	shaderBuilder << "	float g_alphaFix;" << std::endl;
	shaderBuilder << "	vec3 g_fogColor;" << std::endl;
	shaderBuilder << "};" << std::endl;

	if(caps.texClampS == TEXTURE_CLAMP_MODE_REGION_REPEAT || caps.texClampT == TEXTURE_CLAMP_MODE_REGION_REPEAT)
	{
		shaderBuilder << s_andFunction << std::endl;
		shaderBuilder << s_orFunction << std::endl;
	}

	shaderBuilder << "float combineColors(float a, float b)" << std::endl;
	shaderBuilder << "{" << std::endl;
	shaderBuilder << "	uint aInt = uint(a * 255.0);" << std::endl;
	shaderBuilder << "	uint bInt = uint(b * 255.0);" << std::endl;
	shaderBuilder << "	uint result = min((aInt * bInt) >> 7, 255u);" << std::endl;
	shaderBuilder << "	return float(result) / 255.0;" << std::endl;
	shaderBuilder << "}" << std::endl;

	shaderBuilder << "vec4 expandAlpha(vec4 inputColor)" << std::endl;
	shaderBuilder << "{" << std::endl;
	if(caps.texUseAlphaExpansion)
	{
		shaderBuilder << "	float alpha = mix(g_texA0, g_texA1, inputColor.a);" << std::endl;
		if(caps.texBlackIsTransparent)
		{
			shaderBuilder << "	float black = inputColor.r + inputColor.g + inputColor.b;" << std::endl;
			shaderBuilder << "	if(black == 0.0) alpha = 0.0;" << std::endl;
		}
		shaderBuilder << "	return vec4(inputColor.rgb, alpha);" << std::endl;
	}
	else
	{
		shaderBuilder << "	return inputColor;" << std::endl;
	}
	shaderBuilder << "}" << std::endl;

	shaderBuilder << "void main()" << std::endl;
	shaderBuilder << "{" << std::endl;

	if(useFramebufferFetch && caps.hasDestAlphaTest)
	{
		switch(caps.destAlphaTestRef)
		{
		case 0:
			shaderBuilder << "	if(fragColor.a >= 0.5) discard;" << std::endl;
			break;
		case 1:
			shaderBuilder << "	if(fragColor.a < 0.5) discard;" << std::endl;
			break;
		}
	}

	shaderBuilder << "	highp vec3 texCoord = v_texCoord;" << std::endl;
	shaderBuilder << "	texCoord.st /= texCoord.p;" << std::endl;

	const bool indexedBilinear = caps.isIndexedTextureSource() && caps.texBilinearFilter;
	if(!indexedBilinear && ((caps.texClampS != TEXTURE_CLAMP_MODE_STD) || (caps.texClampT != TEXTURE_CLAMP_MODE_STD)))
	{
		shaderBuilder << "	texCoord.st *= g_textureSize.st;" << std::endl;
		if(caps.texSourceMode == TEXTURE_SOURCE_MODE_STD && caps.texBilinearFilter && caps.texClampS == TEXTURE_CLAMP_MODE_REGION_CLAMP)
		{
			shaderBuilder << "	texCoord.s = clamp(texCoord.s, g_clampMin.s + 0.5, g_clampMax.s + 0.5);" << std::endl;
		}
		else
		{
			shaderBuilder << GenerateTexCoordClampingSection(static_cast<TEXTURE_CLAMP_MODE>(caps.texClampS), "s");
		}
		if(caps.texSourceMode == TEXTURE_SOURCE_MODE_STD && caps.texBilinearFilter && caps.texClampT == TEXTURE_CLAMP_MODE_REGION_CLAMP)
		{
			shaderBuilder << "	texCoord.t = clamp(texCoord.t, g_clampMin.t + 0.5, g_clampMax.t + 0.5);" << std::endl;
		}
		else
		{
			shaderBuilder << GenerateTexCoordClampingSection(static_cast<TEXTURE_CLAMP_MODE>(caps.texClampT), "t");
		}
		shaderBuilder << "	texCoord.st /= g_textureSize.st;" << std::endl;
	}

	shaderBuilder << "	vec4 textureColor = vec4(1, 1, 1, 1);" << std::endl;
	if(caps.isIndexedTextureSource())
	{
		const int maxPalIdx = (caps.texSourceMode == TEXTURE_SOURCE_MODE_IDX4) ? 15 : 255;
		if(!caps.texBilinearFilter)
		{
			shaderBuilder << "	int colorIndex = clamp(int(texture(g_texture, texCoord.st).r * 255.0 + 0.5), 0, " << maxPalIdx << ");" << std::endl;
			shaderBuilder << "	textureColor = expandAlpha(texelFetch(g_palette, ivec2(colorIndex, 0), 0));" << std::endl;
		}
		else
		{
			// PS2 GS bilinear sampling centers texel i at i + 0.5 (matches GSH_VulkanDrawDesktop).
			shaderBuilder << "	highp vec2 texPos = texCoord.st * g_textureSize - 0.5;" << std::endl;
			shaderBuilder << "	highp vec2 texBase = floor(texPos);" << std::endl;
			shaderBuilder << "	highp vec2 f = texPos - texBase;" << std::endl;
			if(useTextureGather)
			{
				// Snap gather UV to the exact center of the 2x2 quad (texBase + 1.0) / texSize so
				// TMU fixed-point floor(uv * size - 0.5) = floor(texBase + 0.5) == texBase on all GPUs.
				shaderBuilder << "	vec4 gathered = textureGather(g_texture, (texBase + 1.0) * g_texelSize, 0) * 255.0 + 0.5;" << std::endl;
				shaderBuilder << "	ivec4 idx = clamp(ivec4(gathered), ivec4(0), ivec4(" << maxPalIdx << "));" << std::endl;
				shaderBuilder << "	vec4 tl = expandAlpha(texelFetch(g_palette, ivec2(idx.w, 0), 0));" << std::endl;
				shaderBuilder << "	vec4 tr = expandAlpha(texelFetch(g_palette, ivec2(idx.z, 0), 0));" << std::endl;
				shaderBuilder << "	vec4 bl = expandAlpha(texelFetch(g_palette, ivec2(idx.x, 0), 0));" << std::endl;
				shaderBuilder << "	vec4 br = expandAlpha(texelFetch(g_palette, ivec2(idx.y, 0), 0));" << std::endl;
			}
			else
			{
				// Clamp/wrap the two texel coordinates individually (required for REGION_CLAMP/REGION_REPEAT
				// so bilinear never reads past clampMax into neighboring atlas tiles).
				auto emitClampTapAxis = [&](TEXTURE_CLAMP_MODE mode, const char* varName, const char* axis) {
					switch(mode)
					{
					case TEXTURE_CLAMP_MODE_STD:
						break;
					case TEXTURE_CLAMP_MODE_CLAMP:
					case TEXTURE_CLAMP_MODE_REGION_CLAMP:
						shaderBuilder << "	" << varName << "." << axis << " = clamp(" << varName << "." << axis
						              << ", g_clampMin." << axis << ", g_clampMax." << axis << ");" << std::endl;
						break;
					case TEXTURE_CLAMP_MODE_REGION_REPEAT:
						shaderBuilder << "	" << varName << "." << axis << " = or(int(and(int(" << varName << "." << axis
						              << "), int(g_clampMin." << axis << "))), int(g_clampMax." << axis << "));" << std::endl;
						break;
					case TEXTURE_CLAMP_MODE_REGION_REPEAT_SIMPLE:
						shaderBuilder << "	" << varName << "." << axis << " = mod(" << varName << "." << axis
						              << ", g_clampMin." << axis << ") + g_clampMax." << axis << ";" << std::endl;
						break;
					default:
						break;
					}
				};
				shaderBuilder << "	highp vec2 p0 = texBase;" << std::endl;
				shaderBuilder << "	highp vec2 p1 = texBase + 1.0;" << std::endl;
				emitClampTapAxis(static_cast<TEXTURE_CLAMP_MODE>(caps.texClampS), "p0", "x");
				emitClampTapAxis(static_cast<TEXTURE_CLAMP_MODE>(caps.texClampS), "p1", "x");
				emitClampTapAxis(static_cast<TEXTURE_CLAMP_MODE>(caps.texClampT), "p0", "y");
				emitClampTapAxis(static_cast<TEXTURE_CLAMP_MODE>(caps.texClampT), "p1", "y");
				shaderBuilder << "	highp vec2 uv0 = (p0 + 0.5) * g_texelSize;" << std::endl;
				shaderBuilder << "	highp vec2 uv1 = (p1 + 0.5) * g_texelSize;" << std::endl;
				shaderBuilder << "	int tlIdx = clamp(int(texture(g_texture, vec2(uv0.x, uv0.y)).r * 255.0 + 0.5), 0, " << maxPalIdx << ");" << std::endl;
				shaderBuilder << "	int trIdx = clamp(int(texture(g_texture, vec2(uv1.x, uv0.y)).r * 255.0 + 0.5), 0, " << maxPalIdx << ");" << std::endl;
				shaderBuilder << "	int blIdx = clamp(int(texture(g_texture, vec2(uv0.x, uv1.y)).r * 255.0 + 0.5), 0, " << maxPalIdx << ");" << std::endl;
				shaderBuilder << "	int brIdx = clamp(int(texture(g_texture, vec2(uv1.x, uv1.y)).r * 255.0 + 0.5), 0, " << maxPalIdx << ");" << std::endl;
				shaderBuilder << "	vec4 tl = expandAlpha(texelFetch(g_palette, ivec2(tlIdx, 0), 0));" << std::endl;
				shaderBuilder << "	vec4 tr = expandAlpha(texelFetch(g_palette, ivec2(trIdx, 0), 0));" << std::endl;
				shaderBuilder << "	vec4 bl = expandAlpha(texelFetch(g_palette, ivec2(blIdx, 0), 0));" << std::endl;
				shaderBuilder << "	vec4 br = expandAlpha(texelFetch(g_palette, ivec2(brIdx, 0), 0));" << std::endl;
			}

			shaderBuilder << "	vec4 tA = mix(tl, tr, f.x);" << std::endl;
			shaderBuilder << "	vec4 tB = mix(bl, br, f.x);" << std::endl;
			shaderBuilder << "	textureColor = mix(tA, tB, f.y);" << std::endl;
		}
	}
	else if(caps.texSourceMode == TEXTURE_SOURCE_MODE_STD)
	{
		shaderBuilder << "	textureColor = expandAlpha(texture(g_texture, texCoord.st));" << std::endl;
	}

	if(caps.texSourceMode != TEXTURE_SOURCE_MODE_NONE)
	{
		if(!caps.texHasAlpha)
		{
			shaderBuilder << "	textureColor.a = 1.0;" << std::endl;
		}

		switch(caps.texFunction)
		{
		case TEX0_FUNCTION_MODULATE:
			shaderBuilder << "	textureColor.rgb = clamp(textureColor.rgb * v_color.rgb * 2.0, 0.0, 1.0);" << std::endl;
			if(!caps.texHasAlpha)
			{
				shaderBuilder << "	textureColor.a = v_color.a;" << std::endl;
			}
			else
			{
				shaderBuilder << "	textureColor.a = combineColors(textureColor.a, v_color.a);" << std::endl;
			}
			break;
		case TEX0_FUNCTION_DECAL:
			if(!caps.texHasAlpha)
			{
				shaderBuilder << "	textureColor.a = v_color.a;" << std::endl;
			}
			break;
		case TEX0_FUNCTION_HIGHLIGHT:
			shaderBuilder << "	textureColor.rgb = clamp(textureColor.rgb * v_color.rgb * 2.0, 0.0, 1.0) + v_color.aaa;" << std::endl;
			if(!caps.texHasAlpha)
			{
				shaderBuilder << "	textureColor.a = v_color.a;" << std::endl;
			}
			else
			{
				shaderBuilder << "	textureColor.a += v_color.a;" << std::endl;
			}
			break;
		case TEX0_FUNCTION_HIGHLIGHT2:
			shaderBuilder << "	textureColor.rgb = clamp(textureColor.rgb * v_color.rgb * 2.0, 0.0, 1.0) + v_color.aaa;" << std::endl;
			if(!caps.texHasAlpha)
			{
				shaderBuilder << "	textureColor.a = v_color.a;" << std::endl;
			}
			break;
		default:
			assert(0);
			break;
		}
	}
	else
	{
		shaderBuilder << "	textureColor = v_color;" << std::endl;
	}

	if(useFramebufferFetch)
	{
		shaderBuilder << "	bool outputColor = true;" << std::endl;
		shaderBuilder << "	bool outputAlpha = true;" << std::endl;
	}
	if(useFramebufferFetchDepth)
	{
		shaderBuilder << "	bool outputDepth = true;" << std::endl;
	}

	if(caps.hasAlphaTest)
	{
		shaderBuilder << GenerateAlphaTestSection(static_cast<ALPHA_TEST_METHOD>(caps.alphaTestMethod), static_cast<ALPHA_TEST_FAIL_METHOD>(caps.alphaFailMethod));
	}

	// ----------------------
	// Prepare final color and alpha values before blending and writing

	if(caps.hasFog)
	{
		shaderBuilder << "	vec3 finalColor = mix(textureColor.rgb, g_fogColor, v_fog);" << std::endl;
	}
	else
	{
		shaderBuilder << "	vec3 finalColor = textureColor.xyz;" << std::endl;
	}

	//For proper alpha blending, alpha has to be multiplied by 2 (0x80 -> 1.0)
#ifdef USE_DUALSOURCE_BLENDING
	shaderBuilder << "	float finalAlpha = textureColor.a;" << std::endl;
	shaderBuilder << "	blendColor.a = clamp(textureColor.a * 2.0, 0.0, 1.0);" << std::endl;
#else
	if(m_hasFramebufferFetchExtension)
	{
		shaderBuilder << "	float finalAlpha = textureColor.a;" << std::endl;
	}
	else
	{
		//This has the side effect of not writing a proper value in the framebuffer (should write alpha "as is")
		shaderBuilder << "	float finalAlpha = clamp(textureColor.a * 2.0, 0.0, 1.0);" << std::endl;
	}
#endif

	if(useFramebufferFetch)
	{
		if(caps.hasAlphaBlend)
		{
			shaderBuilder << GenerateAlphaBlendSection(
			    static_cast<ALPHABLEND_ABD>(caps.alphaBlendA), static_cast<ALPHABLEND_ABD>(caps.alphaBlendB),
			    static_cast<ALPHABLEND_C>(caps.alphaBlendC), static_cast<ALPHABLEND_ABD>(caps.alphaBlendD));
		}

		shaderBuilder << "	if(outputColor)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		fragColor.xyz = finalColor;" << std::endl;
		shaderBuilder << "	}" << std::endl;

		shaderBuilder << "	if(outputAlpha)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		fragColor.a = finalAlpha;" << std::endl;
		shaderBuilder << "	}" << std::endl;
	}
	else
	{
		shaderBuilder << "	fragColor.xyz = finalColor;" << std::endl;
		shaderBuilder << "	fragColor.a = finalAlpha;" << std::endl;

		if(caps.colorOutputWhite)
		{
			shaderBuilder << "	fragColor.xyz = vec3(1, 1, 1);" << std::endl;
		}
	}

	// ----------------------

	if(useFramebufferFetchDepth)
	{
		if(caps.alphaTestDepthTest_DepthFetch)
		{
			shaderBuilder << "	highp float dstDepth = gl_LastFragDepthARM;" << std::endl;
			if(caps.alphaTestDepthTestEqual_DepthFetch)
			{
				shaderBuilder << "	if(!(v_depth >= dstDepth)) discard;" << std::endl;
			}
			else
			{
				shaderBuilder << "	if(!(v_depth > dstDepth)) discard;" << std::endl;
			}
			shaderBuilder << "	gl_FragDepth = outputDepth ? v_depth : dstDepth;" << std::endl;
		}
		else
		{
			shaderBuilder << "	if(outputDepth)" << std::endl;
			shaderBuilder << "	{" << std::endl;
			shaderBuilder << "		gl_FragDepth = v_depth;" << std::endl;
			shaderBuilder << "	}" << std::endl;
			shaderBuilder << "	else" << std::endl;
			shaderBuilder << "	{" << std::endl;
			shaderBuilder << "		gl_FragDepth = gl_LastFragDepthARM;" << std::endl;
			shaderBuilder << "	}" << std::endl;
		}
	}
	else if(!useVertexDepth)
	{
		shaderBuilder << "	gl_FragDepth = v_depth;" << std::endl;
	}
	// When useVertexDepth is true (GL_ZERO_TO_ONE clip control), depth is written via gl_Position.z so Early-Z / LRZ / FPK stays enabled.

	// ----------------------

	shaderBuilder << "}" << std::endl;

	auto shaderSource = shaderBuilder.str();

	Framework::OpenGl::CShader result(GL_FRAGMENT_SHADER);
	result.SetSource(shaderSource.c_str(), shaderSource.size());
	FRAMEWORK_MAYBE_UNUSED bool compilationResult = result.Compile();
	assert(compilationResult);

	CHECKGLERROR();

	return result;
}

std::string CGSH_OpenGL::GenerateTexCoordClampingSection(TEXTURE_CLAMP_MODE clampMode, const char* coordinate)
{
	std::stringstream shaderBuilder;

	switch(clampMode)
	{
	case TEXTURE_CLAMP_MODE_STD:
		//Using the GPU's built-in clamping, nothing to do.
		break;
	case TEXTURE_CLAMP_MODE_CLAMP:
		shaderBuilder << "	texCoord." << coordinate << " = clamp(texCoord." << coordinate
		              << ", g_clampMin." << coordinate << ", g_clampMax." << coordinate << ");" << std::endl;
		break;
	case TEXTURE_CLAMP_MODE_REGION_CLAMP:
		shaderBuilder << "	texCoord." << coordinate << " = min(g_clampMax." << coordinate << ", "
		              << "max(g_clampMin." << coordinate << ", texCoord." << coordinate << "));" << std::endl;
		break;
	case TEXTURE_CLAMP_MODE_REGION_REPEAT:
		shaderBuilder << "	texCoord." << coordinate << " = or(int(and(int(texCoord." << coordinate << "), "
		              << "int(g_clampMin." << coordinate << "))), int(g_clampMax." << coordinate << "));";
		break;
	case TEXTURE_CLAMP_MODE_REGION_REPEAT_SIMPLE:
		shaderBuilder << "	texCoord." << coordinate << " = mod(texCoord." << coordinate << ", "
		              << "g_clampMin." << coordinate << ") + g_clampMax." << coordinate << ";" << std::endl;
		break;
	default:
		assert(false);
		break;
	}

	std::string shaderSource = shaderBuilder.str();
	return shaderSource;
}

std::string CGSH_OpenGL::GenerateAlphaTestSection(ALPHA_TEST_METHOD testMethod, ALPHA_TEST_FAIL_METHOD failMethod)
{
	std::stringstream shaderBuilder;

	const char* test = "	if(false)";

	//testMethod is the condition to pass the test
	switch(testMethod)
	{
	case ALPHA_TEST_NEVER:
		test = "	if(true)";
		break;
	case ALPHA_TEST_ALWAYS:
		test = "	if(false)";
		break;
	case ALPHA_TEST_LESS:
		test = "	if(textureColorAlphaInt >= g_alphaRef)";
		break;
	case ALPHA_TEST_LEQUAL:
		test = "	if(textureColorAlphaInt > g_alphaRef)";
		break;
	case ALPHA_TEST_EQUAL:
		test = "	if(textureColorAlphaInt != g_alphaRef)";
		break;
	case ALPHA_TEST_GEQUAL:
		test = "	if(textureColorAlphaInt < g_alphaRef)";
		break;
	case ALPHA_TEST_GREATER:
		test = "	if(textureColorAlphaInt <= g_alphaRef)";
		break;
	case ALPHA_TEST_NOTEQUAL:
		test = "	if(textureColorAlphaInt == g_alphaRef)";
		break;
	default:
		assert(false);
		break;
	}

	shaderBuilder << "	uint textureColorAlphaInt = uint(textureColor.a * 255.0);" << std::endl;
	shaderBuilder << test << std::endl;
	shaderBuilder << "	{" << std::endl;

	switch(failMethod)
	{
	case ALPHA_TEST_FAIL_KEEP:
		// No write at all
		shaderBuilder << "		discard;" << std::endl;
		break;
	case ALPHA_TEST_FAIL_FBONLY:
		// Only write color and alpha
		// TODO: We cannot prevent depth from being written at the moment
		// Failure note: We rather accept writing depth here, than discarding the
		// whole pixel, as most games work better with this hack.
		// Breaks foliage in some games (Grandia X/3, Naruto, etc.)
		// If we have depth buffer fetch, we can properly handle it.
		if(m_hasFramebufferFetchDepthExtension)
		{
			shaderBuilder << "		outputDepth = false;" << std::endl;
		}
		break;
	case ALPHA_TEST_FAIL_ZBONLY:
		// Only write depth
		if(m_hasFramebufferFetchExtension)
		{
			shaderBuilder << "		outputColor = false;" << std::endl;
			shaderBuilder << "		outputAlpha = false;" << std::endl;
		}
		else
		{
			// TODO: Prevent framebuffer writing without extension
			shaderBuilder << "		discard;" << std::endl;
			// Failure note: This also discards depth
		}
		break;
	case ALPHA_TEST_FAIL_RGBONLY:
		// Only write color
		if(m_hasFramebufferFetchExtension)
		{
			shaderBuilder << "		outputAlpha = false;" << std::endl;
		}
		if(m_hasFramebufferFetchDepthExtension)
		{
			shaderBuilder << "		outputDepth = false;" << std::endl;
		}
		// TODO: Prevent alpha and depth writing without extension
		// Failure note: We are somewhat out of luck, and just draw the pixel as is.
		// This is completely wrong, but nothing we can do about it at this point.
		break;
	}

	shaderBuilder << "	}" << std::endl;

	auto shaderSource = shaderBuilder.str();
	return shaderSource;
}

std::string CGSH_OpenGL::GenerateAlphaBlendSection(ALPHABLEND_ABD factorA, ALPHABLEND_ABD factorB,
                                                   ALPHABLEND_C factorC, ALPHABLEND_ABD factorD)
{
	static const auto getABDParam =
	    [](unsigned int abd) {
		    switch(abd)
		    {
		    default:
			    assert(false);
			    [[fallthrough]];
		    case ALPHABLEND_ABD_CS:
			    return "finalColor";
		    case ALPHABLEND_ABD_CD:
			    return "fragColor.xyz";
		    case ALPHABLEND_ABD_ZERO:
			    return "vec3(0, 0, 0)";
		    }
	    };
	static const auto getCParam =
	    [](unsigned int abd) {
		    switch(abd)
		    {
		    default:
			    assert(false);
			    [[fallthrough]];
		    case ALPHABLEND_C_AS:
			    return "finalAlpha";
		    case ALPHABLEND_C_AD:
			    return "fragColor.a";
		    case ALPHABLEND_C_FIX:
			    return "g_alphaFix";
		    }
	    };

	auto valueA = getABDParam(factorA);
	auto valueB = getABDParam(factorB);
	auto valueC = getCParam(factorC);
	auto valueD = getABDParam(factorD);

	std::stringstream shaderBuilder;
	shaderBuilder << "	finalColor = (" << valueA << " - " << valueB << ") * (" << valueC << " * 2.0) + " << valueD << ";" << std::endl;

	auto shaderSource = shaderBuilder.str();
	return shaderSource;
}

Framework::OpenGl::ProgramPtr CGSH_OpenGL::GeneratePresentProgram()
{
	Framework::OpenGl::CShader vertexShader(GL_VERTEX_SHADER);
	Framework::OpenGl::CShader pixelShader(GL_FRAGMENT_SHADER);

	{
		std::stringstream shaderBuilder;
		shaderBuilder << GLSL_VERSION << std::endl;
		shaderBuilder << "in vec2 a_position;" << std::endl;
		shaderBuilder << "in vec2 a_texCoord;" << std::endl;
		shaderBuilder << "out vec2 v_texCoord;" << std::endl;
		shaderBuilder << "uniform vec2 g_texCoordScale;" << std::endl;
		shaderBuilder << "void main()" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	v_texCoord = a_texCoord * g_texCoordScale;" << std::endl;
		shaderBuilder << "	gl_Position = vec4(a_position, 0, 1);" << std::endl;
		shaderBuilder << "}" << std::endl;

		vertexShader.SetSource(shaderBuilder.str().c_str());
		FRAMEWORK_MAYBE_UNUSED bool result = vertexShader.Compile();
		assert(result);
	}

	{
		std::stringstream shaderBuilder;
		shaderBuilder << GLSL_VERSION << std::endl;
		shaderBuilder << "precision mediump float;" << std::endl;
		shaderBuilder << "in vec2 v_texCoord;" << std::endl;
		shaderBuilder << "out vec4 fragColor;" << std::endl;
		shaderBuilder << "uniform sampler2D g_texture;" << std::endl;
		shaderBuilder << "uniform int g_postProcessMode;" << std::endl;
		shaderBuilder << "uniform int g_visualEnhancement;" << std::endl;
		shaderBuilder << "uniform vec2 g_texSize;" << std::endl;
		shaderBuilder << "uniform vec2 g_vpSize;" << std::endl;
		shaderBuilder << "uniform vec2 g_uvMax;" << std::endl;
		shaderBuilder << "vec4 sampleClamped(vec2 uv, vec2 uvMin, vec2 uvMax)" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	return texture(g_texture, clamp(uv, uvMin, uvMax));" << std::endl;
		shaderBuilder << "}" << std::endl;
		shaderBuilder << "float calcLuma(vec3 c)" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	return dot(c, vec3(0.299, 0.587, 0.114));" << std::endl;
		shaderBuilder << "}" << std::endl;
		shaderBuilder << "vec3 extractGlow(vec3 rgb)" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));" << std::endl;
		shaderBuilder << "	float maxC = max(rgb.r, max(rgb.g, rgb.b));" << std::endl;
		shaderBuilder << "	float minC = min(rgb.r, min(rgb.g, rgb.b));" << std::endl;
		shaderBuilder << "	float energy = 0.45 * luma + 0.55 * maxC + 0.18 * (maxC - minC);" << std::endl;
		shaderBuilder << "	float soft = clamp(energy - 0.52, 0.0, 0.32);" << std::endl;
		shaderBuilder << "	soft = (soft * soft) / 0.64;" << std::endl;
		shaderBuilder << "	float contrib = max(soft, energy - 0.68) / max(energy, 1e-4);" << std::endl;
		shaderBuilder << "	vec3 b = clamp(rgb * contrib, 0.0, 1.0);" << std::endl;
		shaderBuilder << "	float bl = dot(b, vec3(0.2126, 0.7152, 0.0722));" << std::endl;
		shaderBuilder << "	return clamp(vec3(bl) + (b - vec3(bl)) * 1.35, 0.0, 1.0);" << std::endl;
		shaderBuilder << "}" << std::endl;
		shaderBuilder << "vec4 sampleRgss(vec2 uv, vec2 uvMin, vec2 uvMax, vec2 downScale, vec2 invTex)" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	vec2 r = max(downScale - vec2(1.0), vec2(0.0)) * 0.5 * invTex;" << std::endl;
		shaderBuilder << "	vec2 rMin = r * 0.35;" << std::endl;
		shaderBuilder << "	vec4 t0 = sampleClamped(uv + vec2(-r.x,    -rMin.y), uvMin, uvMax);" << std::endl;
		shaderBuilder << "	vec4 t1 = sampleClamped(uv + vec2( rMin.x, -r.y   ), uvMin, uvMax);" << std::endl;
		shaderBuilder << "	vec4 t2 = sampleClamped(uv + vec2(-rMin.x,  r.y   ), uvMin, uvMax);" << std::endl;
		shaderBuilder << "	vec4 t3 = sampleClamped(uv + vec2( r.x,     rMin.y), uvMin, uvMax);" << std::endl;
		shaderBuilder << "	return (t0 + t1 + t2 + t3) * 0.25;" << std::endl;
		shaderBuilder << "}" << std::endl;
		shaderBuilder << "vec4 sampleSsaa(vec2 uv, vec2 uvMin, vec2 uvMax, vec2 downScale, vec2 invTex)" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	float maxScale = max(downScale.x, downScale.y);" << std::endl;
		shaderBuilder << "	if(maxScale > 2.25)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		vec2 r = max(downScale - vec2(1.0), vec2(0.0)) * 0.40 * invTex;" << std::endl;
		shaderBuilder << "		vec4 c  = sampleClamped(uv, uvMin, uvMax);" << std::endl;
		shaderBuilder << "		vec4 n  = sampleClamped(uv + vec2( 0.0, -r.y), uvMin, uvMax);" << std::endl;
		shaderBuilder << "		vec4 s  = sampleClamped(uv + vec2( 0.0,  r.y), uvMin, uvMax);" << std::endl;
		shaderBuilder << "		vec4 w  = sampleClamped(uv + vec2(-r.x,  0.0), uvMin, uvMax);" << std::endl;
		shaderBuilder << "		vec4 e  = sampleClamped(uv + vec2( r.x,  0.0), uvMin, uvMax);" << std::endl;
		shaderBuilder << "		vec4 nw = sampleClamped(uv + vec2(-r.x, -r.y), uvMin, uvMax);" << std::endl;
		shaderBuilder << "		vec4 ne = sampleClamped(uv + vec2( r.x, -r.y), uvMin, uvMax);" << std::endl;
		shaderBuilder << "		vec4 sw = sampleClamped(uv + vec2(-r.x,  r.y), uvMin, uvMax);" << std::endl;
		shaderBuilder << "		vec4 se = sampleClamped(uv + vec2( r.x,  r.y), uvMin, uvMax);" << std::endl;
		shaderBuilder << "		return c * 0.20 + (n + s + w + e) * 0.125 + (nw + ne + sw + se) * 0.075;" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "	if(maxScale > 1.05)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		return sampleRgss(uv, uvMin, uvMax, downScale, invTex);" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "	return sampleClamped(uv, uvMin, uvMax);" << std::endl;
		shaderBuilder << "}" << std::endl;
		shaderBuilder << "vec4 sampleNeighbor(vec2 uv, vec2 uvMin, vec2 uvMax, vec2 downScale, vec2 invTex)" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	if(max(downScale.x, downScale.y) > 1.05)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		return sampleRgss(uv, uvMin, uvMax, downScale, invTex);" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "	return sampleClamped(uv, uvMin, uvMax);" << std::endl;
		shaderBuilder << "}" << std::endl;
		shaderBuilder << "void main()" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	vec2 invTex = 1.0 / max(g_texSize, vec2(1.0));" << std::endl;
		shaderBuilder << "	vec2 uvMin = 0.5 * invTex;" << std::endl;
		shaderBuilder << "	vec2 uvMax = max(g_uvMax - 0.5 * invTex, uvMin);" << std::endl;
		shaderBuilder << "	vec2 dispSize = max(g_texSize * g_uvMax, vec2(1.0));" << std::endl;
		shaderBuilder << "	vec2 downScale = dispSize / max(g_vpSize, vec2(1.0));" << std::endl;
		shaderBuilder << "	vec2 effStep = g_uvMax / min(dispSize, max(g_vpSize, vec2(1.0)));" << std::endl;
		shaderBuilder << "	if(g_postProcessMode == 2)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		// Sharp Bilinear (or SSAA when downsampling)" << std::endl;
		shaderBuilder << "		if(max(downScale.x, downScale.y) > 1.05)" << std::endl;
		shaderBuilder << "		{" << std::endl;
		shaderBuilder << "			fragColor = sampleSsaa(v_texCoord, uvMin, uvMax, downScale, invTex);" << std::endl;
		shaderBuilder << "		}" << std::endl;
		shaderBuilder << "		else" << std::endl;
		shaderBuilder << "		{" << std::endl;
		shaderBuilder << "			vec2 p = v_texCoord * g_texSize - 0.5;" << std::endl;
		shaderBuilder << "			vec2 p0 = floor(p);" << std::endl;
		shaderBuilder << "			vec2 f = p - p0;" << std::endl;
		shaderBuilder << "			vec2 scale = max(g_vpSize / dispSize, vec2(1.0));" << std::endl;
		shaderBuilder << "			vec2 fSharp = clamp((f - 0.5) * scale + 0.5, 0.0, 1.0);" << std::endl;
		shaderBuilder << "			vec2 uvSharp = (p0 + fSharp + 0.5) * invTex;" << std::endl;
		shaderBuilder << "			fragColor = sampleClamped(uvSharp, uvMin, uvMax);" << std::endl;
		shaderBuilder << "		}" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "	else if(g_postProcessMode == 3)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		// AMD FidelityFX CAS (output-pitch with SSAA when downsampling)" << std::endl;
		shaderBuilder << "		vec4 c = sampleSsaa(v_texCoord, uvMin, uvMax, downScale, invTex);" << std::endl;
		shaderBuilder << "		vec3 n = sampleNeighbor(v_texCoord + vec2(0.0, -effStep.y), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 s = sampleNeighbor(v_texCoord + vec2(0.0,  effStep.y), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 w = sampleNeighbor(v_texCoord + vec2(-effStep.x, 0.0), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 e = sampleNeighbor(v_texCoord + vec2( effStep.x, 0.0), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 mn = min(c.rgb, min(min(n, s), min(w, e)));" << std::endl;
		shaderBuilder << "		vec3 mx = max(c.rgb, max(max(n, s), max(w, e)));" << std::endl;
		shaderBuilder << "		vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));" << std::endl;
		shaderBuilder << "		vec3 wt = amp * (-0.17857);" << std::endl;
		shaderBuilder << "		vec3 res = clamp((c.rgb + (n + s + w + e) * wt) / (1.0 + 4.0 * wt), 0.0, 1.0);" << std::endl;
		shaderBuilder << "		fragColor = vec4(res, c.a);" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "	else if(g_postProcessMode == 4)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		// Fast luminance edge-directed FXAA (output-pitch with SSAA when downsampling)" << std::endl;
		shaderBuilder << "		vec4 rgbM  = sampleSsaa(v_texCoord, uvMin, uvMax, downScale, invTex);" << std::endl;
		shaderBuilder << "		vec3 rgbNW = sampleNeighbor(v_texCoord + vec2(-effStep.x, -effStep.y), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 rgbNE = sampleNeighbor(v_texCoord + vec2( effStep.x, -effStep.y), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 rgbSW = sampleNeighbor(v_texCoord + vec2(-effStep.x,  effStep.y), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 rgbSE = sampleNeighbor(v_texCoord + vec2( effStep.x,  effStep.y), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		float lumaM  = calcLuma(rgbM.rgb);" << std::endl;
		shaderBuilder << "		float lumaNW = calcLuma(rgbNW);" << std::endl;
		shaderBuilder << "		float lumaNE = calcLuma(rgbNE);" << std::endl;
		shaderBuilder << "		float lumaSW = calcLuma(rgbSW);" << std::endl;
		shaderBuilder << "		float lumaSE = calcLuma(rgbSE);" << std::endl;
		shaderBuilder << "		float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));" << std::endl;
		shaderBuilder << "		float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));" << std::endl;
		shaderBuilder << "		vec2 dir;" << std::endl;
		shaderBuilder << "		dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));" << std::endl;
		shaderBuilder << "		dir.y =  ((lumaNW + lumaSW) - (lumaNE + lumaSE));" << std::endl;
		shaderBuilder << "		float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * 0.03125, 0.0078125);" << std::endl;
		shaderBuilder << "		float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);" << std::endl;
		shaderBuilder << "		dir = clamp(dir * rcpDirMin, vec2(-8.0), vec2(8.0)) * effStep;" << std::endl;
		shaderBuilder << "		vec3 rgbA = 0.5 * (" << std::endl;
		shaderBuilder << "			sampleNeighbor(v_texCoord + dir * -0.1666667, uvMin, uvMax, downScale, invTex).rgb +" << std::endl;
		shaderBuilder << "			sampleNeighbor(v_texCoord + dir *  0.1666667, uvMin, uvMax, downScale, invTex).rgb);" << std::endl;
		shaderBuilder << "		vec3 rgbB = rgbA * 0.5 + 0.25 * (" << std::endl;
		shaderBuilder << "			sampleNeighbor(v_texCoord + dir * -0.5, uvMin, uvMax, downScale, invTex).rgb +" << std::endl;
		shaderBuilder << "			sampleNeighbor(v_texCoord + dir *  0.5, uvMin, uvMax, downScale, invTex).rgb);" << std::endl;
		shaderBuilder << "		float lumaB = calcLuma(rgbB);" << std::endl;
		shaderBuilder << "		vec3 res = (lumaB < lumaMin || lumaB > lumaMax) ? rgbA : rgbB;" << std::endl;
		shaderBuilder << "		fragColor = vec4(res, rgbM.a);" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "	else if(g_postProcessMode == 1 && g_visualEnhancement != 0)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		// Gentle AMD CAS stacked with Modern Arcade when base mode is Bilinear" << std::endl;
		shaderBuilder << "		vec4 c = sampleSsaa(v_texCoord, uvMin, uvMax, downScale, invTex);" << std::endl;
		shaderBuilder << "		vec3 n = sampleNeighbor(v_texCoord + vec2(0.0, -effStep.y), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 s = sampleNeighbor(v_texCoord + vec2(0.0,  effStep.y), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 w = sampleNeighbor(v_texCoord + vec2(-effStep.x, 0.0), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 e = sampleNeighbor(v_texCoord + vec2( effStep.x, 0.0), uvMin, uvMax, downScale, invTex).rgb;" << std::endl;
		shaderBuilder << "		vec3 mn = min(c.rgb, min(min(n, s), min(w, e)));" << std::endl;
		shaderBuilder << "		vec3 mx = max(c.rgb, max(max(n, s), max(w, e)));" << std::endl;
		shaderBuilder << "		vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));" << std::endl;
		shaderBuilder << "		vec3 wt = amp * (-0.140845);" << std::endl;
		shaderBuilder << "		vec3 res = clamp((c.rgb + (n + s + w + e) * wt) / (1.0 + 4.0 * wt), 0.0, 1.0);" << std::endl;
		shaderBuilder << "		fragColor = vec4(res, c.a);" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "	else if(g_postProcessMode == 1)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		fragColor = sampleSsaa(v_texCoord, uvMin, uvMax, downScale, invTex);" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "	else" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		fragColor = texture(g_texture, v_texCoord);" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "	if(g_visualEnhancement != 0)" << std::endl;
		shaderBuilder << "	{" << std::endl;
		shaderBuilder << "		vec3 c = clamp(fragColor.rgb, 0.0, 1.0);" << std::endl;
		shaderBuilder << "		c = c * (0.88 + 0.12 * c);" << std::endl;
		shaderBuilder << "		c = clamp((c - 0.45) * 1.08 + 0.45, 0.0, 1.0);" << std::endl;
		shaderBuilder << "		float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));" << std::endl;
		shaderBuilder << "		float sat = clamp(max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b)), 0.0, 1.0);" << std::endl;
		shaderBuilder << "		c = clamp(vec3(luma) + (c - vec3(luma)) * (1.0 + 0.24 * (1.0 - sat)), 0.0, 1.0);" << std::endl;
		shaderBuilder << "		vec2 r1 = g_uvMax * vec2(0.0045, 0.0080);" << std::endl;
		shaderBuilder << "		vec2 r2 = g_uvMax * vec2(0.0120, 0.0210);" << std::endl;
		shaderBuilder << "		vec3 glow = vec3(0.0);" << std::endl;
		shaderBuilder << "		glow += extractGlow(sampleClamped(v_texCoord + vec2( r1.x,  0.0), uvMin, uvMax).rgb);" << std::endl;
		shaderBuilder << "		glow += extractGlow(sampleClamped(v_texCoord + vec2(-r1.x,  0.0), uvMin, uvMax).rgb);" << std::endl;
		shaderBuilder << "		glow += extractGlow(sampleClamped(v_texCoord + vec2( 0.0,  r1.y), uvMin, uvMax).rgb);" << std::endl;
		shaderBuilder << "		glow += extractGlow(sampleClamped(v_texCoord + vec2( 0.0, -r1.y), uvMin, uvMax).rgb);" << std::endl;
		shaderBuilder << "		glow += extractGlow(sampleClamped(v_texCoord + vec2( r2.x,  r2.y), uvMin, uvMax).rgb);" << std::endl;
		shaderBuilder << "		glow += extractGlow(sampleClamped(v_texCoord + vec2(-r2.x,  r2.y), uvMin, uvMax).rgb);" << std::endl;
		shaderBuilder << "		glow += extractGlow(sampleClamped(v_texCoord + vec2( r2.x, -r2.y), uvMin, uvMax).rgb);" << std::endl;
		shaderBuilder << "		glow += extractGlow(sampleClamped(v_texCoord + vec2(-r2.x, -r2.y), uvMin, uvMax).rgb);" << std::endl;
		shaderBuilder << "		vec3 bloom = clamp(glow * (0.55 / 8.0), 0.0, 1.0);" << std::endl;
		shaderBuilder << "		fragColor.rgb = 1.0 - (1.0 - c) * (1.0 - bloom);" << std::endl;
		shaderBuilder << "	}" << std::endl;
		shaderBuilder << "}" << std::endl;

		pixelShader.SetSource(shaderBuilder.str().c_str());
		FRAMEWORK_MAYBE_UNUSED bool result = pixelShader.Compile();
		assert(result);
	}

	auto program = std::make_shared<Framework::OpenGl::CProgram>();

	{
		program->AttachShader(vertexShader);
		program->AttachShader(pixelShader);

		glBindAttribLocation(*program, static_cast<GLuint>(PRIM_VERTEX_ATTRIB::POSITION), "a_position");
		glBindAttribLocation(*program, static_cast<GLuint>(PRIM_VERTEX_ATTRIB::TEXCOORD), "a_texCoord");

		FRAMEWORK_MAYBE_UNUSED bool result = program->Link();
		assert(result);
	}

	return program;
}

Framework::OpenGl::ProgramPtr CGSH_OpenGL::GenerateCopyToFbProgram()
{
	Framework::OpenGl::CShader vertexShader(GL_VERTEX_SHADER);
	Framework::OpenGl::CShader pixelShader(GL_FRAGMENT_SHADER);

	{
		std::stringstream shaderBuilder;
		shaderBuilder << GLSL_VERSION << std::endl;
		shaderBuilder << "in vec2 a_position;" << std::endl;
		shaderBuilder << "in vec2 a_texCoord;" << std::endl;
		shaderBuilder << "out vec2 v_texCoord;" << std::endl;
		shaderBuilder << "uniform vec2 g_srcPosition;" << std::endl;
		shaderBuilder << "uniform vec2 g_srcSize;" << std::endl;
		shaderBuilder << "void main()" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	v_texCoord = (a_texCoord * g_srcSize) + g_srcPosition;" << std::endl;
		shaderBuilder << "	gl_Position = vec4(a_position, 0, 1);" << std::endl;
		shaderBuilder << "}" << std::endl;

		vertexShader.SetSource(shaderBuilder.str().c_str());
		FRAMEWORK_MAYBE_UNUSED bool result = vertexShader.Compile();
		assert(result);
	}

	{
		std::stringstream shaderBuilder;
		shaderBuilder << GLSL_VERSION << std::endl;
		shaderBuilder << "precision mediump float;" << std::endl;
		shaderBuilder << "in vec2 v_texCoord;" << std::endl;
		shaderBuilder << "out vec4 fragColor;" << std::endl;
		shaderBuilder << "uniform sampler2D g_texture;" << std::endl;
		shaderBuilder << "void main()" << std::endl;
		shaderBuilder << "{" << std::endl;
		shaderBuilder << "	fragColor = texture(g_texture, v_texCoord);" << std::endl;
		shaderBuilder << "}" << std::endl;

		pixelShader.SetSource(shaderBuilder.str().c_str());
		FRAMEWORK_MAYBE_UNUSED bool result = pixelShader.Compile();
		assert(result);
	}

	auto program = std::make_shared<Framework::OpenGl::CProgram>();

	{
		program->AttachShader(vertexShader);
		program->AttachShader(pixelShader);

		glBindAttribLocation(*program, static_cast<GLuint>(PRIM_VERTEX_ATTRIB::POSITION), "a_position");
		glBindAttribLocation(*program, static_cast<GLuint>(PRIM_VERTEX_ATTRIB::TEXCOORD), "a_texCoord");

		FRAMEWORK_MAYBE_UNUSED bool result = program->Link();
		assert(result);
	}

	return program;
}

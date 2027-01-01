// Version directive is set by Warzone when loading the shader
// (This shader supports GLSL 1.20 - 1.50 core.)

// Texture arrays are supported in:
// 1. core OpenGL 3.0+ (and earlier with EXT_texture_array)
//#if (!defined(GL_ES) && (__VERSION__ < 130))
//#extension GL_EXT_texture_array : require // only enable this on OpenGL < 3.0
//#endif
// 2. OpenGL ES 3.0+
#if (defined(GL_ES) && (__VERSION__ < 300))
#error "Unsupported version of GLES"
#endif

// constants overridden by WZ when loading shaders (do not modify here in the shader source!)
#define WZ_MIP_LOAD_BIAS 0.f
#define WZ_SHADOW_MODE 1
#define WZ_SHADOW_FILTER_SIZE 3
#define WZ_SHADOW_CASCADES_COUNT 3
#define WZ_POINT_LIGHT_ENABLED 0
//

#define WZ_MAX_SHADOW_CASCADES 3

#if (!defined(GL_ES) && (__VERSION__ >= 130)) || (defined(GL_ES) && (__VERSION__ >= 300))
#define NEWGL
#define texture2DArray(tex,coord,bias) texture(tex,coord,bias)
#else
#define texture(tex,uv,bias) texture2D(tex,uv,bias)
#endif

uniform sampler2D lightmap_tex;

// ground texture arrays. layer = ground type
uniform sampler2DArray groundTex;
uniform sampler2DArray groundNormal;
uniform sampler2DArray groundSpecular;
uniform sampler2DArray groundHeight;

// array of scales for ground textures, encoded in mat4. scale_i = groundScale[i/4][i%4]
uniform mat4 groundScale;

// decal texture arrays. layer = decal tile
uniform sampler2DArray decalTex;
uniform sampler2DArray decalNormal;
uniform sampler2DArray decalSpecular;
uniform sampler2DArray decalHeight;

// shadow map
uniform sampler2DArrayShadow shadowMap;

uniform mat4 ViewMatrix;
uniform mat4 ShadowMapMVPMatrix[WZ_MAX_SHADOW_CASCADES];
uniform vec4 ShadowMapCascadeSplits;
uniform int ShadowMapSize;

// sun light colors/intensity:
uniform vec4 emissiveLight;
uniform vec4 ambientLight;
uniform vec4 diffuseLight;
uniform vec4 specularLight;


uniform vec4 cameraPos; // in modelSpace
uniform vec4 sunPos; // in modelSpace, normalized

// fog
uniform int fogEnabled; // whether fog is enabled
uniform float fogEnd;
uniform float fogStart;
uniform vec4 fogColor;

in vec2 uvLightmap;
in vec2 uvDecal;
in vec2 uvGround;
flat in int tile;
flat in uvec4 fgrounds;
in vec4 fgroundWeights;
// Light in tangent space:
in vec3 groundLightDir;
in vec3 groundHalfVec;
in mat2 decal2groundMat2;


in mat3 ModelTangentMatrix;
// For Shadows
in vec3 posModelSpace;
in vec3 posViewSpace;

#ifdef NEWGL
out vec4 FragColor;
#else
// Uses gl_FragColor
#endif

#include "shadow_mapping.glsl"
#include "light.glsl"
#include "pointlights.frag"

vec3 getGroundUv(int i) {
	uint groundNo = fgrounds[i];
	return vec3(uvGround * groundScale[groundNo/4u][groundNo%4u], groundNo);
}

struct BumpData {
	vec4 color;
	vec3 N;
	float gloss;
};

// Steep ground: pictures laid flat from above stretch down walls, so steep parts take them from the side instead.
// x: share seen from above, y: walls facing x, z: walls facing z
vec3 getWallWeights(vec3 n) {
	vec2 side = smoothstep(vec2(0.42f), vec2(0.68f), abs(n.xz));
	float total = side.x + side.y;
	side /= max(total, 1.f);
	return vec3(1.f - min(total, 1.f), side);
}

// soft streaks and stains running down walls
float wallHash(vec2 p) { return fract(sin(dot(p, vec2(127.1f, 311.7f))) * 43758.5453f); }
float wallNoise(vec2 p) {
	vec2 i = floor(p), f = fract(p);
	f = f * f * (3.f - 2.f * f);
	return mix(mix(wallHash(i), wallHash(i + vec2(1.f, 0.f)), f.x), mix(wallHash(i + vec2(0.f, 1.f)), wallHash(i + vec2(1.f, 1.f)), f.x), f.y);
}
float wallStain(vec2 p) { // p: along the wall, down the wall, in world units (one tile = 128)
	float streak = wallNoise(vec2(p.x / 9.f, p.y / 150.f)) * 0.6f + wallNoise(vec2(p.x / 23.f + 7.f, p.y / 260.f)) * 0.4f;
	float patchy = wallNoise(p / 90.f + 3.f);
	return 1.f - 0.30f * smoothstep(0.40f, 0.85f, streak * 0.75f + patchy * 0.35f);
}

vec3 groundPicNormal(vec3 uv, vec2 dx, vec2 dy) {
	vec3 N = textureGrad(groundNormal, uv, dx, dy).xyz;
	return mix(normalize(N * 2.f - 1.f), vec3(0.f,0.f,1.f), vec3(float(N == vec3(0.f,0.f,0.f))));
}

void getGroundWallBM(int i, vec3 wall, vec3 n, inout BumpData res) {
	uint groundNo = fgrounds[i];
	float w = fgroundWeights[i];
	float scale = groundScale[groundNo/4u][groundNo%4u];
	float bias = exp2(WZ_MIP_LOAD_BIAS);
	vec3 pdx = dFdx(posModelSpace) * scale * bias, pdy = dFdy(posModelSpace) * scale * bias;
	vec3 p = posModelSpace * scale;
	if (wall.x > 0.f) {
		vec3 uv = vec3(-p.z, p.x, groundNo);
		vec2 dx = vec2(-pdx.z, pdx.x), dy = vec2(-pdy.z, pdy.x);
		res.color += textureGrad(groundTex, uv, dx, dy) * w * wall.x;
		res.N += groundPicNormal(uv, dx, dy) * w * wall.x;
		res.gloss += textureGrad(groundSpecular, uv, dx, dy).r * w * wall.x;
	}
	if (wall.y > 0.f) { // facing x: along is -z, down is -y
		vec3 uv = vec3(-p.z, -p.y, groundNo);
		vec2 dx = vec2(-pdx.z, -pdx.y), dy = vec2(-pdy.z, -pdy.y);
		vec3 N = groundPicNormal(uv, dx, dy);
		res.color += textureGrad(groundTex, uv, dx, dy) * w * wall.y;
		res.N += vec3(N.x, N.y * sign(n.x), N.z) * w * wall.y;
		res.gloss += textureGrad(groundSpecular, uv, dx, dy).r * w * wall.y;
	}
	if (wall.z > 0.f) { // facing z: along is x, down is -y
		vec3 uv = vec3(p.x, -p.y, groundNo);
		vec2 dx = vec2(pdx.x, -pdx.y), dy = vec2(pdy.x, -pdy.y);
		vec3 N = groundPicNormal(uv, dx, dy);
		res.color += textureGrad(groundTex, uv, dx, dy) * w * wall.z;
		res.N += vec3(N.y * sign(n.z), -N.x, N.z) * w * wall.z;
		res.gloss += textureGrad(groundSpecular, uv, dx, dy).r * w * wall.z;
	}
}

void getGroundBM(int i, inout BumpData res) {
	vec3 uv = getGroundUv(i);
	float w = fgroundWeights[i];
	res.color += texture2DArray(groundTex, uv, WZ_MIP_LOAD_BIAS) * w;
	vec3 N = texture2DArray(groundNormal, uv, WZ_MIP_LOAD_BIAS).xyz;
	N = mix(normalize(N * 2.f - 1.f), vec3(0.f,0.f,1.f), vec3(float(N == vec3(0.f,0.f,0.f))));
	res.N += N * w;
	res.gloss += texture2DArray(groundSpecular, uv, WZ_MIP_LOAD_BIAS).r * w;
}

vec3 blendAddEffectLighting(vec3 a, vec3 b) {
	return a + b;
}

vec4 doBumpMapping(BumpData b, vec3 groundLightDir, vec3 groundHalfVec) {
	vec3 L = normalize(groundLightDir);
	float diffuseFactor = lambertTerm(b.N, L); // diffuse lighting
	float visibility = getShadowVisibility(posModelSpace, posViewSpace, diffuseFactor, 0.001f);
	diffuseFactor = min(diffuseFactor, visibility*diffuseFactor);

	float specularFactor = blinnTerm(b.N, normalize(groundHalfVec), b.gloss, 16.f);

	vec4 lightmap_vec4 = texture(lightmap_tex, uvLightmap, 0.f);

	float adjustedTileBrightness = pow(lightmap_vec4.a, 2.f-lightmap_vec4.a); // ... * tile brightness / ambient occlusion (stored in lightmap.a)

	vec4 adjustedAmbientLight = ambientLight * adjustedTileBrightness;
	vec4 light = adjustedAmbientLight + diffuseLight * diffuseFactor;
	light.rgb = blendAddEffectLighting(light.rgb, (lightmap_vec4.rgb / 1.4f)); // additive color (from environmental point lights / effects)

	vec4 light_spec = specularLight * specularFactor * diffuseFactor;
	light_spec.rgb = blendAddEffectLighting(light_spec.rgb, (lightmap_vec4.rgb / 2.5f)); // additive color (from environmental point lights / effects)
	light_spec *= (b.gloss * b.gloss);

	vec4 res = (b.color*light) + light_spec;

#if WZ_POINT_LIGHT_ENABLED == 1
	// point lights
	vec2 clipSpaceCoord = gl_FragCoord.xy / vec2(float(viewportWidth), float(viewportHeight));
	res += iterateOverAllPointLights(clipSpaceCoord, posModelSpace, b.N, normalize(groundHalfVec - groundLightDir), b.color, b.gloss, ModelTangentMatrix);
#endif

	// Calculate water murkiness based on non-constant-density-fog, see https://iquilezles.org/articles/fog/
	vec3 c2p = normalize(posModelSpace - cameraPos.xyz); // camera to point vector
	vec3 c = normalize(cameraPos.xyz);
	float inscatter = 0.007; // in-scattering
	float extinction = 0.001; // extinction
	float murkyFactor = exp(-c.y * extinction) * (1.0 - exp( -(posModelSpace.y+40.0) * c2p.y * extinction)) / (-c2p.y * extinction);
	float murkiness = inscatter * murkyFactor;
	float waterDeep = 0.003 * murkyFactor;
	murkiness = clamp(murkiness, 0.0, 1.0);
	waterDeep = clamp(waterDeep, 0.0, 1.0);
	res.rgb = mix(res.rgb, (vec3(0.315,0.425,0.475)*vec3(1.0-waterDeep)), murkiness);

	return vec4(res.rgb * lightmap_vec4.a, b.color.a);
}

vec4 main_bumpMapping() {
	BumpData bump;
	bump.color = vec4(0.f);
	bump.N = vec3(0.f);
	bump.gloss = 0.f;
	vec3 n = normalize(cross(dFdx(posModelSpace), dFdy(posModelSpace))); // true direction of this face, so flat ground beside an edge stays flat
	n *= (n.y < 0.f) ? -1.f : 1.f;
	vec3 wall = getWallWeights(n);
	if (wall.x < 1.f) {
		getGroundWallBM(0, wall, n, bump);
		getGroundWallBM(1, wall, n, bump);
		getGroundWallBM(2, wall, n, bump);
		getGroundWallBM(3, wall, n, bump);
		// stains fade in with the smoothed slope, so they have no hard ends
		vec3 soft = getWallWeights(normalize(vec3(ModelTangentMatrix[0][2], ModelTangentMatrix[1][2], ModelTangentMatrix[2][2])));
		float stain = soft.x + soft.y * wallStain(vec2(posModelSpace.z, posModelSpace.y)) + soft.z * wallStain(vec2(posModelSpace.x + 500.f, posModelSpace.y));
		bump.color.rgb *= stain;
		bump.gloss *= stain;
	} else {
		getGroundBM(0, bump);
		getGroundBM(1, bump);
		getGroundBM(2, bump);
		getGroundBM(3, bump);
	}

	if (tile >= 0) {
		vec3 uv = vec3(uvDecal, tile);
		vec4 decalColor = texture2DArray(decalTex, uv, WZ_MIP_LOAD_BIAS);
		float a = decalColor.a;
		// blend color, normal and gloss with ground ones based on alpha
		bump.color = (1.f - a)*bump.color + a*vec4(decalColor.rgb, 1.f);
		vec3 n = texture2DArray(decalNormal, uv, WZ_MIP_LOAD_BIAS).xyz;
		vec3 n_normalized = normalize(n * 2.f - 1.f);
		n = mix(vec3(n_normalized.xy * decal2groundMat2, n_normalized.z), vec3(0.f,0.f,1.f), vec3(float(n == vec3(0.f,0.f,0.f))));
		bump.N = (1.f - a)*bump.N + a*n;
		bump.gloss = (1.f - a)*bump.gloss + a*texture2DArray(decalSpecular, uv, WZ_MIP_LOAD_BIAS).r;
	}
	return doBumpMapping(bump, groundLightDir, groundHalfVec);
}

void main()
{
	vec4 fragColor = main_bumpMapping();

	if (fogEnabled > 0)
	{
		// Calculate linear fog
		float fogFactor = (fogEnd - length(posViewSpace)) / (fogEnd - fogStart);
		fragColor = mix(fragColor, vec4(fogColor.rgb, fragColor.a), clamp(fogFactor, 0.0, 1.0));
	}

	#ifdef NEWGL
	FragColor = fragColor;
	#else
	gl_FragColor = fragColor;
	#endif
}

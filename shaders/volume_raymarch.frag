#version 450

layout(set = 1, binding = 0) uniform sampler3D volumeTexture;
layout(set = 1, binding = 1) uniform sampler2D transferFunction;
// Bricked volumes (3.3): volumeTexture is then an atlas of (brickSize + 2)^3 bricks and this
// holds, per level-0 brick, the atlas slot of the finest resident brick covering it in rgb and
// 255 - its level of detail in alpha (0: nothing resident).
layout(set = 1, binding = 2) uniform sampler3D brickIndex;
// The scene depth copied before the volume layer (flag bit 8; VkAppSceneDepth.cpp).
layout(set = 2, binding = 0) uniform sampler2D sceneDepth;

// Spare components carry the render style (lightVulkanGraphics 3.2) so the block keeps
// its 128-byte size:
//   flags.x  bit 0 jitter, 1 early termination, 2 clip plane, 3 clip box,
//            4 extinction opacity, 5 step normalisation, 6 RGBA texture colour,
//            7 gradient shading, 8 stop at the scene depth (solid surfaces)
//   flags.y  style: 0 composite, 1 maximum intensity, 2 minimum intensity,
//            3 isosurface, 4 average (radiograph)
//   volumeMinimum.w  isovalue (normalised scalar) for the isosurface style
//   volumeMaximum.w  shading strength 0..1 (0 = flat)
//   flags.z          brick size in voxels when the volume is bricked, else 0; the
//                    volume's voxel counts are then cameraWorld.w, clipBoxMinimum.w and
//                    clipBoxMaximum.w
layout(push_constant) uniform VolumePushConstants
{
	vec4 cameraWorld;
	vec4 volumeMinimum;
	vec4 volumeMaximum;
	vec4 clipPlane;
	vec4 clipBoxMinimum;
	vec4 clipBoxMaximum;
	vec4 settings;
	ivec4 flags;
} volume;

layout(location = 0) in vec3 texturePosition;
layout(location = 1) in vec3 viewPosition;
layout(location = 2) flat in vec4 projectionDepthRow;
layout(location = 3) flat in vec4 projectionWRow;
layout(location = 0) out vec4 outColor;

const int STYLE_COMPOSITE = 0;
const int STYLE_MAXIMUM = 1;
const int STYLE_MINIMUM = 2;
const int STYLE_ISOSURFACE = 3;
const int STYLE_AVERAGE = 4;

float randomValue(vec2 coordinate)
{
	return fract(sin(dot(coordinate, vec2(12.9898, 78.233))) * 43758.5453);
}

bool flagEnabled(int bitIndex)
{
	return (volume.flags.x & (1 << bitIndex)) != 0;
}

bool textureColor()
{
	return flagEnabled(6);
}

bool isBricked()
{
	return volume.flags.z > 0;
}

vec3 brickedVoxels()
{
	return vec3(volume.cameraWorld.w, volume.clipBoxMinimum.w, volume.clipBoxMaximum.w);
}

// One filtered sample at a position in the volume's normalised 0..1 space. A bricked
// volume maps it through the brick index into the atlas; bricks that are not resident read
// as zero. Each stored brick carries a one-voxel border, so the hardware's trilinear filter
// never reaches into another brick.
vec4 fetchTexel(vec3 p)
{
	if (!isBricked())
	{
		return texture(volumeTexture, p);
	}
	float brick = float(volume.flags.z);
	vec3 voxel = clamp(p, vec3(0.0), vec3(1.0)) * brickedVoxels();
	ivec3 grid = textureSize(brickIndex, 0);
	ivec3 cell = clamp(ivec3(floor(voxel / brick)), ivec3(0), grid - ivec3(1));
	vec4 entry = texelFetch(brickIndex, cell, 0);
	if (entry.a < 0.5)
	{
		return vec4(0.0);
	}
	vec3 slot = floor(entry.rgb * 255.0 + 0.5);
	// A level-L brick holds the volume at 1/2^L and starts at cell >> L.
	int level = 255 - int(entry.a * 255.0 + 0.5);
	vec3 local = clamp(voxel / float(1 << level) - vec3(cell >> level) * brick, vec3(0.0), vec3(brick));
	vec3 atlasSize = vec3(textureSize(volumeTexture, 0));
	return textureLod(volumeTexture, (slot * (brick + 2.0) + local + 1.0) / atlasSize, 0.0);
}

// Texture-space distance between neighbouring voxels.
vec3 voxelStep()
{
	return isBricked() ? 1.0 / brickedVoxels() : 1.0 / vec3(textureSize(volumeTexture, 0));
}

// The normalised scalar at a texture position (alpha in RGBA mode).
float scalarAt(vec3 p)
{
	vec4 texel = fetchTexel(p);
	return clamp((textureColor() ? texel.a : texel.r) * volume.settings.x, 0.0, 1.0);
}

bool insideVolume(vec3 samplePosition)
{
	vec3 worldPosition = mix(volume.volumeMinimum.xyz, volume.volumeMaximum.xyz, samplePosition);
	bool clipped = flagEnabled(2) && dot(worldPosition, volume.clipPlane.xyz) > volume.clipPlane.w;
	clipped = clipped || (flagEnabled(3) &&
		(any(lessThan(samplePosition, volume.clipBoxMinimum.xyz)) ||
		 any(greaterThan(samplePosition, volume.clipBoxMaximum.xyz))));
	return !clipped && all(greaterThanEqual(samplePosition, vec3(0.0))) &&
		all(lessThanEqual(samplePosition, vec3(1.0)));
}

// World-space gradient of the scalar (central differences, one texel apart).
vec3 gradientAt(vec3 p, vec3 extent)
{
	vec3 texel = voxelStep();
	vec3 g = vec3(
		scalarAt(p + vec3(texel.x, 0.0, 0.0)) - scalarAt(p - vec3(texel.x, 0.0, 0.0)),
		scalarAt(p + vec3(0.0, texel.y, 0.0)) - scalarAt(p - vec3(0.0, texel.y, 0.0)),
		scalarAt(p + vec3(0.0, 0.0, texel.z)) - scalarAt(p - vec3(0.0, 0.0, texel.z)));
	return g / (2.0 * texel * extent);
}

// Headlight Blinn-Phong, two-sided (the gradient's sign depends on the data).
vec3 shade(vec3 rgb, vec3 gradient, vec3 viewDirection, float strength)
{
	float magnitude = length(gradient);
	if (magnitude < 1.0e-6 || strength <= 0.0)
	{
		return rgb;
	}
	vec3 n = gradient / magnitude;
	vec3 l = -viewDirection;
	float diffuse = abs(dot(n, l));
	float specular = pow(diffuse, 40.0) * 0.35;
	vec3 lit = rgb * (0.25 + 0.75 * diffuse) + vec3(specular);
	return mix(rgb, lit, strength);
}

// How far the ray may go from texturePosition (in the march's texture-space units) before it
// meets a solid surface in this pixel; huge when there is none. Points on the eye ray are
// s * viewPosition (s = 1 here), and their depth is (s a + b) / (s c + e) with the projection's
// depth row (a, b) and w row (c, e): solved for the stored depth. The volume's own transform is
// affine, so s measures the same fraction of the ray in its texture space.
float sceneLimit(vec3 cameraTexture)
{
	if (!flagEnabled(8))
	{
		return 1.0e30;
	}
	float depth = texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r;
	if (depth >= 1.0)
	{
		return 1.0e30;
	}
	float a = dot(projectionDepthRow.xyz, viewPosition), b = projectionDepthRow.w;
	float c = dot(projectionWRow.xyz, viewPosition), e = projectionWRow.w;
	float denominator = a - depth * c;
	if (abs(denominator) < 1.0e-12)
	{
		return 1.0e30;
	}
	float s = (depth * e - b) / denominator;
	return max(s - 1.0, 0.0) * length(texturePosition - cameraTexture);
}

vec4 colourOf(vec3 p, float scalar)
{
	vec4 c = texture(transferFunction, vec2(scalar, 0.5));
	if (textureColor())
	{
		c.rgb = fetchTexel(p).rgb;
	}
	return c;
}

void main()
{
	vec3 extent = volume.volumeMaximum.xyz - volume.volumeMinimum.xyz;
	vec3 cameraTexture = (volume.cameraWorld.xyz - volume.volumeMinimum.xyz) / extent;
	vec3 direction = normalize(texturePosition - cameraTexture);
	vec3 worldDirection = normalize(direction * extent);
	vec3 directionSign = mix(
		vec3(-1.0), vec3(1.0), greaterThanEqual(direction, vec3(0.0)));
	vec3 safeDirection = directionSign * max(abs(direction), vec3(1.0e-6));
	vec3 toMinimum = (vec3(0.0) - texturePosition) / safeDirection;
	vec3 toMaximum = (vec3(1.0) - texturePosition) / safeDirection;
	vec3 exitDistance = max(toMinimum, toMaximum);
	float maximumDistance = min(exitDistance.x, min(exitDistance.y, exitDistance.z));
	int stepCount = clamp(int(volume.settings.z + 0.5), 2, 2048);
	float stepLength = maximumDistance / float(stepCount);
	float jitter = flagEnabled(0) ? randomValue(gl_FragCoord.xy) : 0.5;
	vec3 samplePosition = texturePosition + direction * stepLength * jitter;
	// Samples past a solid surface are not taken; the one it cuts counts for the part in front.
	float limit = sceneLimit(cameraTexture);
	int style = volume.flags.y;
	float shading = flagEnabled(7) ? clamp(volume.volumeMaximum.w, 0.0, 1.0) : 0.0;

	if (style == STYLE_MAXIMUM || style == STYLE_MINIMUM || style == STYLE_AVERAGE)
	{
		// Projections: one value per ray, then the transfer function.
		float best = style == STYLE_MINIMUM ? 2.0 : -1.0;
		vec3 bestPosition = samplePosition;
		float sum = 0.0;
		int count = 0;
		for (int index = 0; index < 2048; ++index)
		{
			if (index >= stepCount || stepLength * (jitter + float(index)) > limit)
			{
				break;
			}
			if (insideVolume(samplePosition))
			{
				float s = scalarAt(samplePosition);
				sum += s;
				count += 1;
				if ((style == STYLE_MAXIMUM && s > best) || (style == STYLE_MINIMUM && s < best))
				{
					best = s;
					bestPosition = samplePosition;
				}
			}
			samplePosition += direction * stepLength;
		}
		if (count == 0)
		{
			outColor = vec4(0.0);
			return;
		}
		float value = style == STYLE_AVERAGE ? sum / float(count) : best;
		vec4 c = colourOf(bestPosition, value);
		outColor = vec4(c.rgb, clamp(c.a * max(volume.settings.y * 4.0, 0.0), 0.0, 1.0));
		return;
	}

	if (style == STYLE_ISOSURFACE)
	{
		// First crossing of the isovalue, refined by bisection, shaded by the gradient.
		float iso = clamp(volume.volumeMinimum.w, 0.0, 1.0);
		vec3 previous = samplePosition;
		bool previousInside = false;
		for (int index = 0; index < 2048; ++index)
		{
			if (index >= stepCount || stepLength * (jitter + float(index)) > limit)
			{
				break;
			}
			bool inside = insideVolume(samplePosition);
			if (inside && scalarAt(samplePosition) >= iso)
			{
				vec3 lo = previousInside ? previous : samplePosition;
				vec3 hi = samplePosition;
				for (int k = 0; k < 6 && previousInside; ++k)
				{
					vec3 mid = 0.5 * (lo + hi);
					if (scalarAt(mid) >= iso)
					{
						hi = mid;
					}
					else
					{
						lo = mid;
					}
				}
				vec4 c = colourOf(hi, max(scalarAt(hi), iso));
				vec3 rgb = shade(c.rgb, gradientAt(hi, extent), worldDirection, max(shading, 0.85));
				outColor = vec4(rgb, 1.0);
				return;
			}
			previous = samplePosition;
			previousInside = inside;
			samplePosition += direction * stepLength;
		}
		outColor = vec4(0.0);
		return;
	}

	vec4 accumulated = vec4(0.0);
	for (int index = 0; index < 2048; ++index)
	{
		// The share of this sample's step (centred on it) in front of the solid surface.
		float inFront = clamp((limit - stepLength * (jitter + float(index) - 0.5)) / stepLength, 0.0, 1.0);
		if (index >= stepCount || inFront <= 0.0)
		{
			break;
		}
		if (insideVolume(samplePosition))
		{
			// Flag 6 (VolumeColorSource::TextureRgba): colour from the texture's
			// RGB, and its alpha is the scalar the transfer function maps to opacity
			float scalar = scalarAt(samplePosition);
			vec4 sampleColor = colourOf(samplePosition, scalar);
			if (flagEnabled(4))
			{
				float physicalStepLength = length(direction * extent * stepLength);
				float normalizedStepLength = flagEnabled(5)
					? physicalStepLength / max(volume.settings.w, 1.0e-6)
					: 1.0;
				float extinction = max(volume.settings.x * sampleColor.a *
					volume.settings.y * normalizedStepLength, 0.0);
				sampleColor.a = clamp(1.0 - exp(-extinction * inFront), 0.0, 1.0);
			}
			else
			{
				sampleColor.a = clamp(sampleColor.a * volume.settings.y, 0.0, 1.0);
				sampleColor.a = 1.0 - pow(1.0 - sampleColor.a, inFront);
			}
			if (shading > 0.0 && sampleColor.a > 0.002)
			{
				sampleColor.rgb = shade(sampleColor.rgb, gradientAt(samplePosition, extent), worldDirection, shading);
			}
			sampleColor.rgb *= sampleColor.a;
			accumulated += (1.0 - accumulated.a) * sampleColor;
			if (flagEnabled(1) && accumulated.a >= 0.985)
			{
				break;
			}
		}
		samplePosition += direction * stepLength;
	}
	outColor = accumulated.a > 0.0
		? vec4(accumulated.rgb / accumulated.a, accumulated.a)
		: vec4(0.0);
}

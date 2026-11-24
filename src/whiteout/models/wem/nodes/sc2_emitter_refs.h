// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file sc2_emitter_refs.h
 * @brief The AnimRefs of `PAR_`, `PARC`, `RIB_` and `SRIB`, one row each:
 * (property, M3 field, payload field).
 *
 * The `.m3` import and export walk them (`m3_emitters.h`), and so does a
 * StarCraft II track's rest (`rests.cpp`), which is the payload field the
 * export writes as the AnimRef's `initValue`. Only macros: no record or
 * payload type is named here.
 */

#define WHITEOUT_SC2_PARTICLE_REFS(X)                                                              \
    X(InitialSpeed, initialSpeed, initialSpeed)                                                    \
    X(InitialSpeedRandom, initialSpeedRandom, initialSpeedRandom)                                  \
    X(InitialYaw, initialYaw, initialYaw)                                                          \
    X(InitialPitch, initialPitch, initialPitch)                                                    \
    X(InitialHorizontal, initialHorizontal, initialHorizontal)                                     \
    X(InitialVertical, initialVertical, initialVertical)                                           \
    X(Lifetime, lifetime, lifetime)                                                                \
    X(LifetimeRandom, lifetimeRandom, lifetimeRandom)                                              \
    X(SizeAnimation, sizeAnimation, sizeAnimation)                                                 \
    X(RotationAnimation, rotationAnimation, rotationAnimation)                                     \
    X(ColorStart, colorStart, colorStart)                                                          \
    X(ColorMid, colorMid, colorMid)                                                                \
    X(ColorEnd, colorEnd, colorEnd)                                                                \
    X(EmissionRate, emissionRate, emissionRate)                                                    \
    X(ShapeOuter, shapeOuter, shapeOuter)                                                          \
    X(ShapeInner, shapeInner, shapeInner)                                                          \
    X(OuterRadius, outerRadius, outerRadius)                                                       \
    X(InnerRadius, innerRadius, innerRadius)                                                       \
    X(SizeRandomAnimation, sizeRandomAnimation, sizeRandomAnimation)                               \
    X(RotationRandomAnimation, rotationRandomAnimation, rotationRandomAnimation)                   \
    X(ColorStartRandom, colorStartRandom, colorStartRandom)                                        \
    X(ColorMidRandom, colorMidRandom, colorMidRandom)                                              \
    X(ColorEndRandom, colorEndRandom, colorEndRandom)                                              \
    X(SquirtAmount, squirtAmount, squirtAmount)                                                    \
    X(PitchAmplitude, pitchAmplitude, pitch.amplitude)                                             \
    X(PitchFrequency, pitchFrequency, pitch.frequency)                                             \
    X(YawAmplitude, yawAmplitude, yaw.amplitude)                                                   \
    X(YawFrequency, yawFrequency, yaw.frequency)                                                   \
    X(SpeedAmplitude, speedAmplitude, speed.amplitude)                                             \
    X(SpeedFrequency, speedFrequency, speed.frequency)                                             \
    X(SizeAmplitude, sizeAmplitude, size.amplitude)                                                \
    X(SizeFrequency, sizeFrequency, size.frequency)                                                \
    X(AlphaAmplitude, alphaAmplitude, alpha.amplitude)                                             \
    X(AlphaFrequency, alphaFrequency, alpha.frequency)                                             \
    X(ColorAmplitude, colorAmplitude, color.amplitude)                                             \
    X(ColorFrequency, colorFrequency, color.frequency)                                             \
    X(RotationAmplitude, rotationAmplitude, rotation.amplitude)                                    \
    X(RotationFrequency, rotationFrequency, rotation.frequency)                                    \
    X(HorizontalAmplitude, horizontalAmplitude, horizontal.amplitude)                              \
    X(HorizontalFrequency, horizontalFrequency, horizontal.frequency)                              \
    X(VerticalAmplitude, verticalAmplitude, vertical.amplitude)                                    \
    X(VerticalFrequency, verticalFrequency, vertical.frequency)                                    \
    X(ParticleVelocity, particleVelocity, particleVelocity)                                        \
    X(PhaseShift, phaseShift, phaseShift)                                                          \
    X(AlphaThreshold, alphaThreshold, alphaThreshold)                                              \
    X(UvOffset, uvOffset, uvOffset)                                                                \
    X(UvAngle, uvAngle, uvAngle)                                                                   \
    X(UvTiling, uvTiling, uvTiling)                                                                \
    X(LowerBound, lowerBound, lowerBound)                                                          \
    X(UpperBound, upperBound, upperBound)                                                          \
    X(TrailEmissionRate, trailEmissionRate, trailEmissionRate)

/// A `PARC` keys two: the same properties as its source's, on its own node.
#define WHITEOUT_SC2_COPY_REFS(X)                                                                  \
    X(EmissionRate, emissionRate, emissionRate)                                                    \
    X(SquirtAmount, squirtAmount, squirtAmount)

#define WHITEOUT_SC2_RIBBON_REFS(X)                                                                \
    X(InitialSpeed, initialSpeed, initialSpeed)                                                    \
    X(InitialSpeedRandom, initialSpeedRandom, initialSpeedRandom)                                  \
    X(InitialYaw, initialYaw, initialYaw)                                                          \
    X(InitialPitch, initialPitch, initialPitch)                                                    \
    X(InitialHorizontal, initialHorizontal, initialHorizontal)                                     \
    X(InitialVertical, initialVertical, initialVertical)                                           \
    X(Lifetime, lifetime, lifetime)                                                                \
    X(LifetimeRandom, lifetimeRandom, lifetimeRandom)                                              \
    X(SizeAnimation, sizeAnimation, sizeAnimation)                                                 \
    X(RotationAnimation, rotationAnimation, rotationAnimation)                                     \
    X(ColorStart, colorStart, colorStart)                                                          \
    X(ColorMid, colorMid, colorMid)                                                                \
    X(ColorEnd, colorEnd, colorEnd)                                                                \
    X(MaxLength, maxLength, maxLength)                                                             \
    X(Active, active, active)                                                                      \
    X(YawAmplitude, yawAmplitude, yaw.amplitude)                                                   \
    X(YawFrequency, yawFrequency, yaw.frequency)                                                   \
    X(PitchAmplitude, pitchAmplitude, pitch.amplitude)                                             \
    X(PitchFrequency, pitchFrequency, pitch.frequency)                                             \
    X(SpeedAmplitude, speedAmplitude, speed.amplitude)                                             \
    X(SpeedFrequency, speedFrequency, speed.frequency)                                             \
    X(SizeAmplitude, sizeAmplitude, size.amplitude)                                                \
    X(SizeFrequency, sizeFrequency, size.frequency)                                                \
    X(AlphaAmplitude, alphaAmplitude, alpha.amplitude)                                             \
    X(AlphaFrequency, alphaFrequency, alpha.frequency)                                             \
    X(ParticleVelocity, particleVelocity, particleVelocity)                                        \
    X(Overlay, overlay, overlay)

/// One `SRIB`'s, keyed per element of the ribbon's spline.
#define WHITEOUT_SC2_SPLINE_REFS(X)                                                                \
    X(SplineVelocityBaseFactor, velocityBaseFactor, velocityBaseFactor)                            \
    X(SplineVelocityEndFactor, velocityEndFactor, velocityEndFactor)                               \
    X(SplineYawAmplitude, yawAmplitude, yawVariation.amplitude)                                    \
    X(SplineYawFrequency, yawFrequency, yawVariation.frequency)                                    \
    X(SplinePitchAmplitude, pitchAmplitude, pitchVariation.amplitude)                              \
    X(SplinePitchFrequency, pitchFrequency, pitchVariation.frequency)                              \
    X(SplineVelocityAmplitude, velocityAmplitude, velocityVariation.amplitude)                     \
    X(SplineVelocityFrequency, velocityFrequency, velocityVariation.frequency)                     \
    X(SplineYaw, yaw, yaw)                                                                         \
    X(SplinePitch, pitch, pitch)

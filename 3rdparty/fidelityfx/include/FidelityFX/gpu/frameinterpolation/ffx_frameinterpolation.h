// This file is part of the FidelityFX SDK.
//
// Copyright (C) 2026 Advanced Micro Devices, Inc.
// 
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files(the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and /or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#ifndef FFX_FRAMEINTERPOLATION_H
#define FFX_FRAMEINTERPOLATION_H

// kyty: FFX_MIN16_F.. are colours, weights and masks: 16-bit floats in the FP16 permutation (KYTY_FRAMEGEN_FP16), else 32-bit ones, and
// then this compiles to what it was. A 10-bit colour fits (11 bits of mantissa). Positions, motion vectors and what is made from them stay
// 32-bit: at 2560 pixels a 16-bit float knows only every second one. So do NormalizedDot3 (squares of dark colours) and the PQ curve.
struct InterpolationSourceColor
{
    FFX_MIN16_F3 fRaw;
    FFX_MIN16_F  fBilinearWeightSum;
};

InterpolationSourceColor NewInterpolationSourceColor()
{
    InterpolationSourceColor c;
    c.fRaw = FFX_MIN16_F3(0.0, 0.0, 0.0);
    c.fBilinearWeightSum = FFX_MIN16_F(0.0);
    return c;
}

InterpolationSourceColor SampleTextureBilinear(FfxBoolean isCurrent, FfxFloat32x2 fUv, FfxFloat32x2 fMotionVector, FfxInt32x2 texSize)
{
    InterpolationSourceColor result = NewInterpolationSourceColor();

    FfxFloat32x2 fReprojectedUv = fUv + fMotionVector;
#if KYTY_FI_FILTERED_READS
    // kyty: one read through the texture filter in place of four and a blend by hand. Only where the interpolation rectangle is the whole picture,
    // as Kyty has it: there the filter's repeated edge pixel is what the four weights, without those outside and brought to a sum of 1, come to.
    // The filter's weights have 8 bits. As before, a position with none of its four pixels inside gives nothing.
    const FfxFloat32x2 fPx    = fReprojectedUv * FfxFloat32x2(texSize) - FfxFloat32x2(0.5f, 0.5f);
    const FfxBoolean  bInside = fPx.x > -1.0f && fPx.y > -1.0f && fPx.x < FfxFloat32(texSize.x) && fPx.y < FfxFloat32(texSize.y);
    if (bInside)
    {
        result.fRaw = FFX_MIN16_F3(isCurrent ? SampleCurrentBackbuffer(fReprojectedUv) : SamplePreviousBackbuffer(fReprojectedUv));
        result.fBilinearWeightSum = FFX_MIN16_F(1.0f);
    }
    return result;
#else
    BilinearSamplingData bilinearInfo = GetBilinearSamplingData(fReprojectedUv, texSize);

#if FFX_HALF
    // kyty: the weights are brought to a sum of 1 before the colours come in. A source just inside the border has a weight so small that
    // colour * weight is 0 in 16 bits: divided by the sum afterwards that was a black pixel, and a black line where the camera turned.
    FfxFloat32x4 fWeights = FfxFloat32x4(bilinearInfo.fWeights[0], bilinearInfo.fWeights[1], bilinearInfo.fWeights[2], bilinearInfo.fWeights[3]);
    for (FfxInt32 iCorner = 0; iCorner < 4; iCorner++)
    {
        if (!IsInRect(bilinearInfo.iBasePos + bilinearInfo.iOffsets[iCorner], ColorRectBase(), ColorRectSize()))
            fWeights[iCorner] = 0.0f;
    }
    const FfxFloat32 fSum = dot(fWeights, FfxFloat32x4(1.0f, 1.0f, 1.0f, 1.0f));
    const FFX_MIN16_F4 fShare = FFX_MIN16_F4(fSum > 0.0f ? fWeights / fSum : FfxFloat32x4(0.0f, 0.0f, 0.0f, 0.0f));
    FFX_MIN16_F3 fColor = FFX_MIN16_F3(0.0, 0.0, 0.0);
    for (FfxInt32 iSampleIndex = 0; iSampleIndex < 4; iSampleIndex++)
    {
        const FfxInt32x2 iSamplePos = bilinearInfo.iBasePos + bilinearInfo.iOffsets[iSampleIndex];
        if (fWeights[iSampleIndex] > 0.0f)
        {
            if (isCurrent)
                fColor += FFX_MIN16_F3(LoadCurrentBackbuffer(iSamplePos).rgb) * fShare[iSampleIndex];
            else
                fColor += FFX_MIN16_F3(LoadPreviousBackbuffer(iSamplePos).rgb) * fShare[iSampleIndex];
        }
    }
    result.fRaw               = fColor;
    result.fBilinearWeightSum = FFX_MIN16_F(fSum > 0.0f ? 1.0f : 0.0f); // (it is only asked whether there is any)
#else
    FfxFloat32x3 fColor = FfxFloat32x3(0.0, 0.0, 0.0);
    FfxFloat32 fWeightSum = 0.0f;
    for (FfxInt32 iSampleIndex = 0; iSampleIndex < 4; iSampleIndex++) {

        const FfxInt32x2 iOffset = bilinearInfo.iOffsets[iSampleIndex];
        const FfxInt32x2 iSamplePos = bilinearInfo.iBasePos + iOffset;

        if (IsInRect(iSamplePos, ColorRectBase(), ColorRectSize()))
        {
            FfxFloat32 fWeight = bilinearInfo.fWeights[iSampleIndex];

            if (isCurrent)
                fColor += LoadCurrentBackbuffer(iSamplePos).rgb * fWeight;
            else
                fColor += LoadPreviousBackbuffer(iSamplePos).rgb * fWeight;
            fWeightSum += fWeight;
        }
    }

    //normalize colors
    fColor = (fWeightSum != 0.0f) ? fColor / fWeightSum : FfxFloat32x3(0.0f, 0.0f, 0.0f);

    result.fRaw               = fColor;
    result.fBilinearWeightSum = fWeightSum;
#endif

    return result;
#endif // KYTY_FI_FILTERED_READS
}

void updateInPaintingWeight(inout FfxFloat32 fInPaintingWeight, FfxFloat32 fFactor)
{
    fInPaintingWeight = ffxSaturate(ffxMax(fInPaintingWeight, fFactor));
}

void computeInterpolatedColor(FfxUInt32x2 iPxPos, out FFX_MIN16_F3 fInterpolatedColor, inout FfxFloat32 fInPaintingWeight)
{
    const FfxFloat32x2 fUvInUpscalerOutputSpace = (FfxFloat32x2(iPxPos - ColorRectBase()) + 0.5f) / ColorRectSize();
    const FfxFloat32x2 fUvInScreenSpace       = (FfxFloat32x2(iPxPos) + 0.5f) / DisplaySize();
    const FfxFloat32x2 fLrUvInUpscalerOutputSpace = fUvInUpscalerOutputSpace * (FfxFloat32x2(RenderSize()) / GetMaxRenderSize());

    const FfxFloat32x2 fUvLetterBoxScale = FfxFloat32x2(ColorRectSize()) / DisplaySize();

    // Result in wrong pixel coordinate get motion vector. 
    // game MV are top left aligned, the function scales them to render res UV
    VectorFieldEntry gameMv;
    LoadInpaintedGameFieldMv(fUvInUpscalerOutputSpace, gameMv);

    // OF is done on the back buffers which already have black bars
    VectorFieldEntry ofMv;
    SampleOpticalFlowMotionVectorField(fUvInScreenSpace, ofMv);

    // Binarize disucclusion factor
    FfxFloat32x2 fDisocclusionFactor = FfxFloat32x2(FFX_EQUAL(ffxSaturate(SampleDisocclusionMask(fLrUvInUpscalerOutputSpace).xy), FfxFloat32x2(1.0, 1.0)));

    // kyty: the stored vectors are FSR's half vectors; at the generated frame's phase the source frames lie
    // KytyPrevScale() and KytyCurScale() of them away (both 1 at FSR's 0.5).
    InterpolationSourceColor fPrevColorGame = SampleTextureBilinear(false, fUvInScreenSpace, +gameMv.fMotionVector * KytyPrevScale() * fUvLetterBoxScale, DisplaySize()); // Get in previous frame buffer, the color of interpolated pixel
    InterpolationSourceColor fCurrColorGame = SampleTextureBilinear(true, fUvInScreenSpace, -gameMv.fMotionVector * KytyCurScale() * fUvLetterBoxScale, DisplaySize()); // Get color in current framebuffer, of color of interpolated pixel

    InterpolationSourceColor fPrevColorOF = SampleTextureBilinear(false, fUvInScreenSpace, +ofMv.fMotionVector * KytyPrevScale() * fUvLetterBoxScale, DisplaySize());
    InterpolationSourceColor fCurrColorOF = SampleTextureBilinear(true, fUvInScreenSpace, -ofMv.fMotionVector * KytyCurScale() * fUvLetterBoxScale, DisplaySize());

    FfxFloat32 fDisoccludedFactor = 0.0f;

    // Disocclusion logic
    {
        fDisocclusionFactor.x *= FfxFloat32(!gameMv.bPosOutside); // fDisocclusionFactor.x of 1 means the pos of interpolated pixel is within bounds of previous frame.
        fDisocclusionFactor.y *= FfxFloat32(!gameMv.bNegOutside); // fDisocclusionFactor.y of 1 means the pos of interpolated pixel is within bounds of current frame

        // Inpaint in bi-directional disocclusion areas
        updateInPaintingWeight(fInPaintingWeight, FfxFloat32(length(fDisocclusionFactor) <= FFX_FRAMEINTERPOLATION_EPSILON));

        // kyty: weight of the current frame at the phase (FSR: 0.5), pushed to one source where the other is occluded
        FfxFloat32 t = KytyPhase();
        t += (1.0f - KytyPhase()) * (1 - (fDisocclusionFactor.x));
        t -= KytyPhase() * (1 - (fDisocclusionFactor.y));
        // Say if fDisocclusionFactor.x is 1 and fDisocclusionFactor.y = 0, then t will be 0. fInterpolatedColor will be entirely from fPrevColorGame 
        fInterpolatedColor = ffxLerp(fPrevColorGame.fRaw, fCurrColorGame.fRaw, FFX_MIN16_F(ffxSaturate(t)));
        fDisoccludedFactor = ffxSaturate(1 - ffxMin(fDisocclusionFactor.x, fDisocclusionFactor.y));

        if (fPrevColorGame.fBilinearWeightSum == FFX_MIN16_F(0.0f))
        {
            fInterpolatedColor = fCurrColorGame.fRaw;
        }
        else if (fCurrColorGame.fBilinearWeightSum == FFX_MIN16_F(0.0f))
        {
            fInterpolatedColor = fPrevColorGame.fRaw;
        }
        if (fPrevColorGame.fBilinearWeightSum == FFX_MIN16_F(0) && fCurrColorGame.fBilinearWeightSum == FFX_MIN16_F(0))
        {
            fInPaintingWeight = 1.0f;
        }
    }

    {

        FfxFloat32 ofT = KytyPhase();

        if (fPrevColorOF.fBilinearWeightSum > FFX_MIN16_F(0) && fCurrColorOF.fBilinearWeightSum > FFX_MIN16_F(0))
        {
            ofT = KytyPhase();
        }
        else if (fPrevColorOF.fBilinearWeightSum > FFX_MIN16_F(0))
        {
            ofT = 0;
        } else {
            ofT = 1;
        }

        const FFX_MIN16_F3 ofColor = ffxLerp(fPrevColorOF.fRaw, fCurrColorOF.fRaw, FFX_MIN16_F(ofT));

        FfxFloat32 fOF_Sim = NormalizedDot3(fPrevColorOF.fRaw, fCurrColorOF.fRaw);
        FfxFloat32 fGame_Sim = NormalizedDot3(fPrevColorGame.fRaw, fCurrColorGame.fRaw);

        fGame_Sim = ffxLerp(ffxMax(FFX_FRAMEINTERPOLATION_EPSILON, fGame_Sim), 1.0f, ffxSaturate(fDisoccludedFactor));
        FfxFloat32 fGameMvBias = ffxPow(ffxSaturate(fGame_Sim / ffxMax(FFX_FRAMEINTERPOLATION_EPSILON, fOF_Sim)), 1.0f);

        const FfxFloat32 fFrameIndexFactor = FfxFloat32(FrameIndexSinceLastReset() < 10);
        fGameMvBias = ffxLerp(fGameMvBias, 1.0f, fFrameIndexFactor);

        fInterpolatedColor = ffxLerp(ofColor, fInterpolatedColor, FFX_MIN16_F(ffxSaturate(fGameMvBias)));

        // kyty: GetDebugBarColor() carries Kyty's fallback parameters (ffxFrameInterpolationDispatch): x >= 2 = the border.
        // Where a source position falls outside the screen FSR has one frame only, moved from elsewhere: a vignette drawn
        // over the picture becomes a visible frame in fast motion. There the current frame's own pixel, faded in over the
        // last part of the way to the border.
        // x + 4 = also the edge of something still on screen, + 8 = the steadier local mask (both below).
        FfxFloat32x3     fLocal        = GetDebugBarColor();
        const FfxBoolean bKytySteady = fLocal.x >= 8.0f;
        if (bKytySteady)
            fLocal.x -= 8.0f;
        const FfxBoolean bKytyOccluder = fLocal.x >= 4.0f;
        if (bKytyOccluder)
            fLocal.x -= 4.0f;
        const FfxBoolean bKytyEdge = fLocal.x >= 2.0f;
        if (bKytyEdge)
            fLocal.x -= 2.0f;
        if (bKytyEdge)
        {
            const FfxFloat32x2 fMvPx   = gameMv.fMotionVector * fUvLetterBoxScale * FfxFloat32x2(DisplaySize());
            const FfxFloat32x2 fA      = FfxFloat32x2(iPxPos) + fMvPx * KytyPrevScale();
            const FfxFloat32x2 fB      = FfxFloat32x2(iPxPos) - fMvPx * KytyCurScale();
            const FfxFloat32x2 fMin    = FfxFloat32x2(InterpolationRectBase());
            const FfxFloat32x2 fMax    = fMin + FfxFloat32x2(InterpolationRectSize()) - 1.0f;
            const FfxFloat32x2 fIn     = ffxMin(ffxMin(fA, fB) - fMin, fMax - ffxMax(fA, fB));
            const FfxFloat32   fInside = ffxMin(fIn.x, fIn.y); // < 0: a source is off screen
            const FfxFloat32   fSoft   = ffxMax(1.0f, ffxMin(32.0f, 0.25f * length(fMvPx)));
            const FfxFloat32   fEdge   = length(fMvPx) < 1.0f ? 0.0f : 1.0f - ffxSaturate(fInside / fSoft);
            fInterpolatedColor         = ffxLerp(fInterpolatedColor, FFX_MIN16_F3(LoadCurrentBackbuffer(FfxInt32x2(iPxPos))), FFX_MIN16_F(fEdge));
            fInPaintingWeight          = fInPaintingWeight * (1.0f - fEdge);
        }

        // kyty: the local fallback. x (less the flags) is its strength, y and z the mismatch where it starts and is
        // full. The two source colours along the vectors disagree, and the unmoved pixel agrees better: the content did not
        // move with its vector (a shadow that stays on screen over ground that moves): fade to the current frame there.
        const FfxFloat32x2 fLocalMv = gameMv.fMotionVector * fUvLetterBoxScale;
        if (fLocal.x > 0.0f && fPrevColorGame.fBilinearWeightSum > FFX_MIN16_F(0.0f) && fCurrColorGame.fBilinearWeightSum > FFX_MIN16_F(0.0f)
            && length(fLocalMv * FfxFloat32x2(DisplaySize())) > 0.5f)
        {
            // Nine taps around the pixel of both frames, in place and along the vectors. Their mean mismatch is a soft mask.
            // Their mean luminances find what it misses: inside a shadow that stays on screen while its ground moves, the
            // two sources can both be lit ground, agree, and leave a hole; but then they differ from the two frames'
            // agreeing luminance here. Tuned offline on this title's dumps against real middle frames.
            const FFX_MIN16_F3 fLumaW  = FFX_MIN16_F3(0.2126f, 0.7152f, 0.0722f);
            const FfxFloat32x2 fTap    = FfxFloat32x2(1.0f, 1.0f) * (FfxFloat32(DisplaySize().y) / 360.0f) / FfxFloat32x2(DisplaySize());
            const FfxFloat32x2 fToPrev = fLocalMv * KytyPrevScale();
            const FfxFloat32x2 fToCur  = -fLocalMv * KytyCurScale();
            const FFX_MIN16_F  fZero = FFX_MIN16_F(0.0f);
            FFX_MIN16_F  fMask = fZero, fMaskMax = fZero, fMask2 = fZero, fMask3 = fZero, fP = fZero, fQ = fZero, fA = fZero, fB = fZero;
            FFX_MIN16_F3 fCeil = FFX_MIN16_F3(0.0f, 0.0f, 0.0f);
            for (FfxInt32 iY = -1; iY <= 1; iY++)
            {
                for (FfxInt32 iX = -1; iX <= 1; iX++)
                {
                    const FfxFloat32x2 fUvT = fUvInScreenSpace + FfxFloat32x2(iX, iY) * fTap;
                    const FFX_MIN16_F3 fPc  = FFX_MIN16_F3(SamplePreviousBackbuffer(fUvT));
                    const FFX_MIN16_F3 fQc  = FFX_MIN16_F3(SampleCurrentBackbuffer(fUvT));
                    const FFX_MIN16_F  fPt  = dot(fPc, fLumaW);
                    const FFX_MIN16_F  fQt  = dot(fQc, fLumaW);
                    const FFX_MIN16_F  fAt  = dot(FFX_MIN16_F3(SamplePreviousBackbuffer(fUvT + fToPrev)), fLumaW);
                    const FFX_MIN16_F  fBt  = dot(FFX_MIN16_F3(SampleCurrentBackbuffer(fUvT + fToCur)), fLumaW);
                    const FFX_MIN16_F  fErr = abs(fAt - fBt) / (fBt + FFX_MIN16_F(0.05f));
                    const FFX_MIN16_F  fSt  = abs(fPt - fQt) / (fQt + FFX_MIN16_F(0.05f));
                    const FFX_MIN16_F  fM   = ffxSaturate((fErr - FFX_MIN16_F(fLocal.y)) / FFX_MIN16_F(ffxMax(0.001f, fLocal.z - fLocal.y))) * ffxSaturate((fErr - fSt) / ffxMax(FFX_MIN16_F(0.001f), fErr));
                    fMask += fM;
                    fMask3   = ffxMax(fMask3, ffxMin(fMask2, fM));
                    fMask2   = ffxMax(fMask2, ffxMin(fMaskMax, fM));
                    fMaskMax = ffxMax(fMaskMax, fM);
                    fCeil    = ffxMax(fCeil, ffxMax(fPc, fQc));
                    fP += fPt;
                    fQ += fQt;
                    fA += fAt;
                    fB += fBt;
                }
            }
            const FfxFloat32 fMaskAll = FfxFloat32(fMask), fMaskTop = FfxFloat32(fMaskMax), fMaskThird = FfxFloat32(fMask3);
            const FfxFloat32 fSumP = FfxFloat32(fP), fSumQ = FfxFloat32(fQ), fSumA = FfxFloat32(fA), fSumB = FfxFloat32(fB);
            FfxFloat32 fMaskSum;
            // Half the mean, half the largest: the dragged copy of a shadow left its soft edge outside a mean mask (an
            // outline beside the shadow).
            fMaskSum = fMaskAll * (1.0f / 18.0f) + fMaskTop * 0.5f;
            if (bKytySteady)
            {
                // Steadier from frame to frame: the third largest tap in place of the largest (one tap of fine detail, a
                // skyscraper's windows, no longer switches it), and only where the picture here stays the same.
                const FfxFloat32 fMean = fMaskAll * (1.0f / 9.0f);
                const FfxFloat32 fSame = 1.0f - ffxSaturate((abs(fSumP - fSumQ) / (0.5f * (fSumP + fSumQ) + 0.45f) - 0.08f) / 0.17f);
                fMaskSum = fMean + 0.5f * ffxMax(0.0f, fMaskThird - fMean) * fSame;
                // No pixel brighter than both frames around it (bright specks inside shadows).
                fInterpolatedColor = ffxLerp(fInterpolatedColor, ffxMin(fInterpolatedColor, fCeil), FFX_MIN16_F(fLocal.x));
            }
            const FfxFloat32 fMoved = fMaskSum * (1.0f - ffxSaturate(fDisoccludedFactor));
            const FfxFloat32 fStill = (fSumP + fSumQ) * (1.0f / 18.0f);
            const FfxFloat32 fDiff  = abs((fSumA + fSumB) * (1.0f / 18.0f) - fStill) / (fStill + 0.05f);
            const FfxFloat32 fSelf  = abs(fSumP - fSumQ) * (1.0f / 9.0f) / (fStill + 0.05f);
            const FfxFloat32 fHole  = ffxSaturate((fDiff - 0.12f) / 0.23f) * ffxSaturate(3.0f * (0.4f * fDiff - fSelf) / ffxMax(0.001f, fDiff));
            fInterpolatedColor      = ffxLerp(fInterpolatedColor, FFX_MIN16_F3(LoadCurrentBackbuffer(FfxInt32x2(iPxPos))), FFX_MIN16_F(fLocal.x * ffxMax(fMoved, fHole)));
        }
        if (bKytyOccluder)
        {
            // The edge of something that stays on screen in front of fast ground (the player on a motorbike): a source of the
            // ground's vector lands on it, where the field itself barely moves, and drags a copy of it. Five looks at the field
            // around each source; the current frame, softly, where they do.
            const FfxFloat32x2 fDisp = FfxFloat32x2(DisplaySize());
            const FfxFloat32x2 fFull = 2.0f * fLocalMv * fDisp * (1080.0f / fDisp.y); // whole frame's motion, 1080p pixels
            const FfxFloat32   fMag  = length(fFull);
            if (fMag > 8.0f)
            {
                const FfxFloat32x2 fStep = FfxFloat32x2(5.0f, 5.0f) * (fDisp.y / 1080.0f) / fDisp;
                FfxFloat32x2 fHit = FfxFloat32x2(0.0f, 0.0f);
                for (FfxInt32 iTap = 0; iTap < 5; iTap++)
                {
                    const FfxFloat32x2 fOff = iTap == 0 ? FfxFloat32x2(0.0f, 0.0f)
                        : (iTap < 3 ? FfxFloat32x2(iTap == 1 ? 1.0f : -1.0f, 0.0f) : FfxFloat32x2(0.0f, iTap == 3 ? 1.0f : -1.0f));
                    for (FfxInt32 iSide = 0; iSide < 2; iSide++)
                    {
                        const FfxFloat32x2 fMove = gameMv.fMotionVector * (iSide == 0 ? KytyPrevScale() : -KytyCurScale());
                        const FfxFloat32x2 fUvS  = clamp(fUvInUpscalerOutputSpace + fMove + fOff * fStep, FfxFloat32x2(0.0f, 0.0f), FfxFloat32x2(0.999f, 0.999f));
                        const FfxFloat32x2 fThereMv = LoadInpaintedGameFieldMvVec(fUvS);
                        const FfxFloat32x2 fThere = 2.0f * fThereMv * fUvLetterBoxScale * fDisp * (1080.0f / fDisp.y);
                        const FfxFloat32   fW     = ffxSaturate((length(fThere - fFull) - 0.35f * fMag) / (0.35f * fMag + 4.0f))
                                               * (1.0f - ffxSaturate((length(fThere) - 0.2f * fMag) / (0.2f * fMag + 1.0f)));
                        if (iSide == 0)
                            fHit.x += fW;
                        else
                            fHit.y += fW;
                    }
                }
                const FfxFloat32 fEdgeW = ffxSaturate(0.4f * ffxMax(fHit.x, fHit.y)) * ffxSaturate((fMag - 8.0f) / 16.0f);
                fInterpolatedColor = ffxLerp(fInterpolatedColor, FFX_MIN16_F3(LoadCurrentBackbuffer(FfxInt32x2(iPxPos))), FFX_MIN16_F(fEdgeW));
                fInPaintingWeight  = fInPaintingWeight * (1.0f - fEdgeW);
            }
        }
    }
}

void computeFrameinterpolation(FfxInt32x2 iPxPos)
{
    FFX_MIN16_F3 fColor            = FFX_MIN16_F3(0, 0, 0);
    FfxFloat32   fInPaintingWeight = 0.0f;

    if (IsInRect(iPxPos, InterpolationRectBase(), InterpolationRectSize()) == false)
    {
        // outside this rect copy from current backbuffer
        fColor = FFX_MIN16_F3(LoadCurrentBackbuffer(iPxPos));
    }
    else if (FrameIndexSinceLastReset() == 0)
    {
        // if we just reset copy the current back buffer and don't interpolate
        fColor = FFX_MIN16_F3(LoadCurrentBackbuffer(iPxPos));
    }
    else
    {
        computeInterpolatedColor(iPxPos, fColor, fInPaintingWeight);
    }

    StoreFrameinterpolationOutput(FfxInt32x2(iPxPos), FfxFloat32x4(fColor, fInPaintingWeight));
}

#endif  // FFX_FRAMEINTERPOLATION_H

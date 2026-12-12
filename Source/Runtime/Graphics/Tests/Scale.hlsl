// Mirrors the parameters of TestScaleShader in GraphicsTests.cpp.
struct ScaleParameters
{
    uint* input;
    uint* output;
    uint count;
    uint scale;
    uint bias;
};

[[vk::push_constant]] ScaleParameters parameters;

[numthreads(64, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x < parameters.count)
    {
        parameters.output[thread.x] = parameters.input[thread.x] * parameters.scale + parameters.bias;
    }
}

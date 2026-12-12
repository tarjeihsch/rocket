// Mirrors the parameters of TestMatrixShader in GraphicsTests.cpp. Built a second time with
// MATRIX_ROW_MAJOR, which the parameter check refuses.
struct MatrixParameters
{
    uint* output;
#ifdef MATRIX_ROW_MAJOR
    row_major float4x4 transform;
#else
    float4x4 transform;
#endif
    float after;
};

[[vk::push_constant]] MatrixParameters parameters;

[numthreads(1, 1, 1)]
void CSMain()
{
    for (uint row = 0; row < 4; ++row)
    {
        for (uint column = 0; column < 4; ++column)
        {
            parameters.output[row * 4 + column] = asuint(parameters.transform[row][column]);
        }
    }
    parameters.output[16] = asuint(mul(parameters.transform, float4(1.0, 2.0, 3.0, 4.0)).x);
    parameters.output[17] = asuint(parameters.after);
}

// The root SRV receives the native address of an interior buffer location.
ByteAddressBuffer input : register(t0);
RWByteAddressBuffer output : register(u0);

[numthreads(1, 1, 1)]
void main()
{
    output.Store(0, input.Load(4) + 1);
}

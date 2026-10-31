// This is the renderer's address-in-constants model, including pointer chasing.
struct Constants
{
    uint64_t address;
};

[[vk::push_constant]] Constants constants;
RWByteAddressBuffer output : register(u0);

[numthreads(1, 1, 1)]
void main()
{
    uint64_t next = vk::RawBufferLoad<uint64_t>(constants.address, 8);
    output.Store(0, vk::RawBufferLoad<uint>(next, 4));
}

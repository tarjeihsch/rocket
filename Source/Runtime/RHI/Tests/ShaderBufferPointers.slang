struct Node
{
    uint* next;
    uint value;
};

struct Constants
{
    Node* root;
};

ConstantBuffer<Constants> constants;
RWStructuredBuffer<uint> output;

[shader("compute")]
[numthreads(1, 1, 1)]
void main()
{
    uint* next = constants.root->next;
    output[0] = *next;
}

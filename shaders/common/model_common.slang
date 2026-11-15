module model_common;

import model_interop;
import flags_interop;

[ForceInline]
public uint ModelRow(uint modelIndex, uint flags, uint modelCopy)
{
    return modelIndex + ((flags & INSTANCE_FLAG_DYNAMIC_MODEL) != 0 ? modelCopy : 0);
}

[ForceInline]
public Model LoadModel(Model* models, Instance instance, uint modelCopy)
{
    return models[ModelRow(instance.modelIndex, instance.flags, modelCopy)];
}

[ForceInline]
public bool IsDeformed(Instance instance)
{
    return instance.deformIndex != DEFORM_INDEX_NONE;
}

[ForceInline]
public DeformedVertex LoadDeformedVertex(DeformedVertex* pool, int vertexDelta, uint templateIndex)
{
    return pool[templateIndex + uint(vertexDelta)];
}

[ForceInline]
public float3 DeformedPosition(DeformedVertex vertex)
{
    return float3(vertex.positionX, vertex.positionY, vertex.positionZ);
}

[ForceInline]
public VertexAttribute DeformedAttribute(VertexAttribute templateAttribute, DeformedVertex vertex)
{
    templateAttribute.normalOct = vertex.normal;
    templateAttribute.tangentOct = vertex.tangent;
    return templateAttribute;
}

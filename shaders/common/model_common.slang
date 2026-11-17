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

[ForceInline]
public uint HitFirstIndex(Primitive primitive, DeformedGeometry* deformTable, Instance instance, uint triangleIndex)
{
    uint base = IsDeformed(instance) ? deformTable[instance.deformIndex].indexOffset : primitive.indexOffset;
    return base + triangleIndex * 3;
}

/**
 * A deformed instance's triangle lists are local to its template; this is the template vertex the index names.
 */
[ForceInline]
public uint HitVertexIndex(DeformedGeometry* deformTable, Instance instance, uint index)
{
    return IsDeformed(instance) ? deformTable[instance.deformIndex].templateVertexBase + index : index;
}

[ForceInline]
public VertexAttribute HitAttribute(VertexAttribute* attributes, DeformedGeometry* deformTable, Instance instance, uint index)
{
    uint vertex = HitVertexIndex(deformTable, instance, index);
    VertexAttribute attribute = attributes[vertex];
    if (IsDeformed(instance)) {
        DeformedGeometry row = deformTable[instance.deformIndex];
        attribute = DeformedAttribute(attribute, LoadDeformedVertex(row.vertices, row.vertexDelta, vertex));
    }
    return attribute;
}

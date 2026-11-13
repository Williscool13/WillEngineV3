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

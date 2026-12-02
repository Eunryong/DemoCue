"""Exports the picture model: PE-Core-B-16 (Apache-2.0) with the class prompts baked in.

Input  "image":  float32 [1, 3, 224, 224], RGB, (pixel / 255 - 0.5) / 0.5
Output "scores": float32 [C], per class the best patch's cosine similarity to the class prompts
Output "patch":  int64 [C], that patch's index on the 14 x 14 grid (row-major)

Patch tokens go through the attention-pool head's value path (MaskCLIP), so each patch lands in
the text embedding space. Classes and prompts must stay in the order of kPictureClasses in
src/engine/include/democue/picture.h. Run with torch, open_clip_torch and timm installed:
    python scripts/export_picture_model.py models/picture_pe_core_b16.onnx
"""
import sys

import open_clip
import torch

CLASSES = [  # (class, prompts); a class scores the max over its prompts
    ("character", ["a cartoon mascot character"]),
    ("map", ["a map"]),
    ("image", ["a photo", "a photo of food", "a photo of a car"]),
    ("chart", ["a bar chart", "a line chart", "a donut chart"]),
]
NAME = "PE-Core-B-16"


class PictureModel(torch.nn.Module):
    def __init__(self, model, text, owner):
        super().__init__()
        self.trunk = model.visual.trunk
        self.register_buffer("text", text)    # [P, D] normalized prompt embeddings
        self.register_buffer("owner", owner)  # [P] class index of each prompt

    def forward(self, image):
        t = self.trunk
        pool = t.attn_pool
        d = pool.proj.in_features
        tokens = t.forward_features(image)[:, t.num_prefix_tokens:]
        v = tokens @ pool.kv.weight[d:].T + pool.kv.bias[d:]
        h = pool.proj(v)
        h = h + pool.mlp(pool.norm(h))
        patches = t.head(t.fc_norm(h))[0]
        patches = patches / patches.norm(dim=-1, keepdim=True)
        sim = patches @ self.text.T                        # [N, P]
        best, where = sim.max(dim=0)                       # per prompt
        classes = int(self.owner.max()) + 1
        scores = torch.full((classes,), -1.0).scatter_reduce(0, self.owner, best, "amax")
        pick = torch.stack([torch.where(self.owner == c, best, torch.tensor(-2.0)).argmax() for c in range(classes)])
        return scores, where[pick]


def main(out):
    model, _, _ = open_clip.create_model_and_transforms(NAME, pretrained="meta")
    model.eval()
    prompts = [p for _, ps in CLASSES for p in ps]
    owner = torch.tensor([i for i, (_, ps) in enumerate(CLASSES) for _ in ps])
    with torch.no_grad():
        text = model.encode_text(open_clip.get_tokenizer(NAME)(prompts)).float()
    text = text / text.norm(dim=-1, keepdim=True)
    wrapped = PictureModel(model, text, owner).eval()
    torch.onnx.export(wrapped, torch.zeros(1, 3, 224, 224), out, input_names=["image"],
                      output_names=["scores", "patch"], opset_version=17, dynamo=False)


if __name__ == "__main__":
    main(sys.argv[1])

"""Export CKIP GPT2 as an ONNX scorer for the reranker (crates/zhuin-core/src/rerank.rs).

  python export_gpt2_onnx.py <out dir> [--model ckiplab/gpt2-base-chinese]

Writes <out dir>/rerank.onnx and <out dir>/rerank_vocab.txt (bert-base-chinese vocab, one token per line).
Graph: input_ids int64 [batch, len] (first column = [CLS]), attention_mask int64 [batch, len]
       -> logprob float32 [batch]: sum over positions 1.. of log P(token | prefix), padding masked out.
"""
import argparse
import os
import shutil

import huggingface_hub
import torch
from transformers import GPT2Config, GPT2LMHeadModel


class Scorer(torch.nn.Module):
    def __init__(self, lm):
        super().__init__()
        self.lm = lm

    def forward(self, input_ids, attention_mask):
        logits = self.lm(input_ids=input_ids, attention_mask=attention_mask, use_cache=False).logits
        lp = torch.log_softmax(logits[:, :-1].float(), -1)
        lp = lp.gather(2, input_ids[:, 1:].unsqueeze(-1)).squeeze(-1)
        return (lp * attention_mask[:, 1:].to(lp.dtype)).sum(1)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("out")
    p.add_argument("--model", default="ckiplab/gpt2-base-chinese")
    a = p.parse_args()
    os.makedirs(a.out, exist_ok=True)
    lm = GPT2LMHeadModel(GPT2Config.from_pretrained(a.model, attn_implementation="eager"))
    weights = huggingface_hub.hf_hub_download(a.model, "pytorch_model.bin")
    lm.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True), strict=False)
    lm.tie_weights()
    m = Scorer(lm).eval()
    ids = torch.randint(100, 8000, (4, 9))
    mask = torch.ones_like(ids)
    path = os.path.join(a.out, "rerank.onnx")
    torch.onnx.export(
        m, (ids, mask), path, input_names=["input_ids", "attention_mask"], output_names=["logprob"],
        dynamic_axes={"input_ids": {0: "batch", 1: "len"}, "attention_mask": {0: "batch", 1: "len"},
                      "logprob": {0: "batch"}},
        opset_version=17, dynamo=False)
    shutil.copy(huggingface_hub.hf_hub_download(a.model, "vocab.txt"), os.path.join(a.out, "rerank_vocab.txt"))
    with torch.no_grad():
        print("reference logprob for the export batch:", m(ids, mask).tolist())
    print("wrote", path)


if __name__ == "__main__":
    main()

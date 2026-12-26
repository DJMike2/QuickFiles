"""Small embeddings through the installed llama.cpp engine, on the GPU when it has room."""
from app.ai.llm_server import ContextTooLargeError, LLMServer, LLMServerError
from app.ai.model_runtime import ModelRuntime

# On the GPU, files are indexed several times faster, but the encoder needs ~0.4 GB beside the
# search model; smaller or unknown GPUs keep it on the CPU.
GPU_VRAM_GB = 7.5


class EmbeddingRuntime(ModelRuntime):
    def __init__(self, binary_manager, model_manager):
        super().__init__()
        self.binary_manager = binary_manager
        self.model_manager = model_manager

    def _new_server(self):
        layers = 99 if self.binary_manager.hardware.vram_gb >= GPU_VRAM_GB else 0
        return LLMServer(self.binary_manager, self.model_manager.embedding_model_path,
                         {'n_gpu_layers': layers, 'context_tokens': self.info['context_tokens'],
                          'threads': 2, 'pooling': self.info['pooling']}, embedding=True)

    def prestart(self, cancelled=None):
        # Downloads stay in the normal indexing path, with its progress/errors.
        if self.binary_manager.is_available and self.model_manager.embedding_downloaded:
            return self._load_async(cancelled=cancelled)

    @property
    def info(self):
        return self.model_manager.embedding_model_info

    @property
    def dimensions(self):
        return self.info['dimensions']

    @property
    def fingerprint(self):
        return self.info['sha256']

    def embed(self, texts, status_cb=None, progress_cb=None, cancelled=None, *, query=False):
        """Search encoders are trained with different prefixes for queries and documents."""
        try:
            return self._embed(texts, status_cb, progress_cb, cancelled, query=query)
        except InterruptedError:
            self.shutdown()
            raise

    def _embed(self, texts, status_cb, progress_cb, cancelled, *, query):
        import numpy as np

        cancelled = cancelled or (lambda: False)
        if cancelled():
            raise InterruptedError('Search stopped')
        if not texts:
            return np.empty((0, self.dimensions), dtype=np.float32)
        if not self.model_manager.embedding_downloaded and status_cb:
            status_cb('Downloading the small local search model…')
        self.model_manager.download_embedding(progress_cb, cancelled)
        server = self._ensure_started(status_cb, cancelled)

        def encode(batch):
            if cancelled():
                raise InterruptedError('Search stopped')
            try:
                return server.embed(batch)
            except ContextTooLargeError:
                if len(batch) > 1:
                    middle = len(batch) // 2
                    return encode(batch[:middle]) + encode(batch[middle:])
                if len(batch[0]) > 128:
                    return encode([batch[0][:len(batch[0]) // 2]])
                raise

        prefix = self.info['query_prefix' if query else 'document_prefix']
        rows = []
        for offset in range(0, len(texts), 4):
            rows.extend(encode([prefix + text[:self.info['max_chars']] for text in texts[offset:offset+4]]))
        if cancelled():
            raise InterruptedError('Search stopped')
        vectors = np.asarray(rows, dtype=np.float32)
        if vectors.shape != (len(texts), self.dimensions) or not np.isfinite(vectors).all():
            raise LLMServerError('The search model returned invalid vectors')
        lengths = np.linalg.norm(vectors, axis=1, keepdims=True)
        if (lengths <= 0).any():
            raise LLMServerError('The search model returned an empty vector')
        return vectors / lengths

"""Exercise the optional CUDA build with synthetic text, an image and grouping."""
from concurrent.futures import ThreadPoolExecutor
from io import BytesIO
from pathlib import Path

from PIL import Image

from app.ai.binary_manager import BinaryManager
from app.ai.hardware_probe import probe
from app.ai.model_manager import ModelManager
from app.ai.runtime import AIRuntime
from app.config import app_data_path


def main():
    data = app_data_path()
    runtime = AIRuntime(BinaryManager(data, probe()), ModelManager(data / "models"))
    if not runtime.available or not runtime.cuda_server:
        raise SystemExit("Finish Setup AI and set QUICKFILES_CUDA_SERVER to the new server's absolute path.")

    texts = (
        "File: notes.txt\nLake Victoria water quality meeting in Nairobi.",
        "File: invitation.txt\n東京駅の近くで開催する写真展のご案内。日曜日の午後二時に開場します。",
        "File: tareas.txt\nRevisar las facturas del proyecto y enviar el presupuesto actualizado.",
        "File: schedule.txt\nTrain departs from Central Station at 10 AM on Saturday.",
    )
    image = BytesIO()
    Image.new("RGB", (224, 224), "skyblue").save(image, "JPEG")
    try:
        server = runtime.prestart().result()
        if server.backend != "cuda" or Path(server._process.args[0]) != runtime.cuda_server:
            raise SystemExit("QuickFiles fell back to an installed engine.")
        # Each call goes through the app's schema validation. Switch between
        # drafting and grouping to exercise graph reuse across different tasks.
        runtime.describe_file(texts[0])
        with ThreadPoolExecutor(max_workers=runtime.slots) as pool:
            for count in (4, 2, 1):
                list(pool.map(runtime.describe_file, texts[:count]))
                runtime.same_thing("July budget", "July budget report")
        runtime.describe_file("File: swatch.jpg", picture=image.getvalue())
        runtime.judge_named("1. Atlas (meeting notes)\n2. Apollo (invoices)", 1, "Atlas")
        runtime.describe_file(texts[2])
        print(f"Text, image and grouping requests passed with {runtime.slots} server slot(s).")
    finally:
        runtime.shutdown()


if __name__ == "__main__":
    main()

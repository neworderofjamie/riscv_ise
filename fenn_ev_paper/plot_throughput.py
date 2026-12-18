import numpy as np
import matplotlib.pyplot as plt
from pandas import read_csv
import seaborn as sns
import plot_settings


data = read_csv("throughput_True_perf.csv")

data["derived_sim_time"] = (data["Num neuron update cycles"] + data["Num event processing cycles"]) / 125e6
data["derived_rtof"] = data["derived_sim_time"] / 0.1
data["sops"] = (data["Num spikes"] * data["Stride"]) / data["derived_sim_time"] / 1e9

dense_data = data[data["Dense connectivity"]]
sparse_data = data[~data["Dense connectivity"]]

sparse_data["equivalent_sops"] = (sparse_data["Num spikes"] * sparse_data["Num neurons"]) / sparse_data["derived_sim_time"] / 1e9

fig, axes = plt.subplots(2, 1, figsize=(plot_settings.column_width, 2.5), sharex=True)
sparse_actor = axes[0].plot(sparse_data["Num neurons"], sparse_data["derived_rtof"], label="Sparse")
dense_actor = axes[0].plot(dense_data["Num neurons"], dense_data["derived_rtof"], label="Dense")
axes[0].axhline(1.0, linestyle="--", color="gray")
axes[1].plot(sparse_data["Num neurons"], sparse_data["sops"], color=sparse_actor[0].get_color())
axes[1].plot(dense_data["Num neurons"], dense_data["sops"], color=dense_actor[0].get_color())
sparse_effective_actor = axes[1].plot(sparse_data["Num neurons"], sparse_data["equivalent_sops"], 
                                      color=sparse_actor[0].get_color(), linestyle="--")

axes[0].set_ylabel("Realtime\nfactor")
axes[1].set_ylabel("Throughput\n[GSOP/s]")
axes[1].set_xlabel("Number of neurons")

for a in axes:
    sns.despine(ax=a)
    a.xaxis.grid(False)
    
fig.legend([dense_actor[0], sparse_actor[0], sparse_effective_actor[0]], ["Dense", "Sparse", "Sparse effective"], 
            ncol=3, loc="lower center", frameon=False)
fig.tight_layout(pad=0, rect=[0.0, (0.12 if plot_settings.paper else 0.0), 1.0, 1.0])

if not plot_settings.presentation:
    fig.savefig("throughout.pdf")
plt.show()

// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2019-2020, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022, Linaro Ltd
 */
#include <linux/auxiliary_bus.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/rpmsg.h>
#include <linux/slab.h>
#include <linux/soc/qcom/pdr.h>
#include <linux/soc/qcom/pmic_glink.h>
#include <linux/spinlock.h>

#define PMIC_GLINK_SEND_TIMEOUT (5 * HZ)
#define PMIC_GLINK_PRIMARY_CHANNEL "PMIC_RTR_ADSP_APPS"
#define PMIC_GLINK_SOCCP_CHANNEL "PMIC_RTR_SOCCP_APPS"
#define PMIC_GLINK_LOG_CHANNEL "PMIC_LOGS_ADSP_APPS"

enum {
	PMIC_GLINK_CLIENT_BATT = 0,
	PMIC_GLINK_CLIENT_ALTMODE,
	PMIC_GLINK_CLIENT_UCSI,
};

struct pmic_glink_data {
	unsigned long	client_mask;
	const char	*channel_name;
	const char	*charger_pdr_service_name;
	const char	*charger_pdr_service_path;
};

struct pmic_glink {
	struct device *dev;
	struct pdr_handle *pdr;
	struct list_head node;
	const char *channel_name;

	struct rpmsg_endpoint *ept;

	const struct pmic_glink_data *data;
	unsigned long client_mask;

	struct auxiliary_device altmode_aux;
	struct auxiliary_device ps_aux;
	struct auxiliary_device ucsi_aux;
	struct platform_device *battery_pdev;

	/* serializing client_state and pdr_state updates */
	struct mutex state_lock;
	unsigned int client_state;
	unsigned int pdr_state;
	bool pdr_available;

	/* serializing clients list updates */
	spinlock_t client_lock;
	struct list_head clients;
};

static LIST_HEAD(pmic_glink_devices);
static DEFINE_MUTEX(__pmic_glink_lock);

struct pmic_glink_client {
	struct list_head node;

	struct pmic_glink *pg;
	unsigned int id;

	void (*cb)(const void *data, size_t len, void *priv);
	void (*pdr_notify)(void *priv, int state);
	void *priv;
};

static void _devm_pmic_glink_release_client(struct device *dev, void *res)
{
	struct pmic_glink_client *client = (struct pmic_glink_client *)res;
	struct pmic_glink *pg = client->pg;
	unsigned long flags;

	spin_lock_irqsave(&pg->client_lock, flags);
	list_del(&client->node);
	spin_unlock_irqrestore(&pg->client_lock, flags);
}

struct pmic_glink_client *devm_pmic_glink_client_alloc(struct device *dev,
						       unsigned int id,
						       void (*cb)(const void *, size_t, void *),
						       void (*pdr)(void *, int),
						       void *priv)
{
	struct pmic_glink_client *client;
	struct pmic_glink *pg = dev_get_drvdata(dev->parent);

	client = devres_alloc(_devm_pmic_glink_release_client, sizeof(*client), GFP_KERNEL);
	if (!client)
		return ERR_PTR(-ENOMEM);

	client->pg = pg;
	client->id = id;
	client->cb = cb;
	client->pdr_notify = pdr;
	client->priv = priv;
	INIT_LIST_HEAD(&client->node);

	devres_add(dev, client);

	return client;
}
EXPORT_SYMBOL_GPL(devm_pmic_glink_client_alloc);

void pmic_glink_client_register(struct pmic_glink_client *client)
{
	struct pmic_glink *pg = client->pg;
	unsigned long flags;

	guard(mutex)(&pg->state_lock);
	spin_lock_irqsave(&pg->client_lock, flags);

	list_add(&client->node, &pg->clients);
	client->pdr_notify(client->priv, pg->client_state);

	spin_unlock_irqrestore(&pg->client_lock, flags);
}
EXPORT_SYMBOL_GPL(pmic_glink_client_register);

int pmic_glink_send(struct pmic_glink_client *client, void *data, size_t len)
{
	struct pmic_glink *pg = client->pg;
	bool timeout_reached = false;
	unsigned long start;
	int ret;

	guard(mutex)(&pg->state_lock);
	if (!pg->ept) {
		return -ECONNRESET;
	}

	start = jiffies;
	for (;;) {
		ret = rpmsg_send(pg->ept, data, len);
		if (ret != -EAGAIN)
			break;

		if (timeout_reached) {
			ret = -ETIMEDOUT;
			break;
		}

		usleep_range(1000, 5000);
		timeout_reached = time_after(jiffies, start + PMIC_GLINK_SEND_TIMEOUT);
	}

	return ret;
}
EXPORT_SYMBOL_GPL(pmic_glink_send);

static int pmic_glink_rpmsg_callback(struct rpmsg_device *rpdev, void *data,
				     int len, void *priv, u32 addr)
{
	struct pmic_glink_client *client;
	struct pmic_glink_hdr *hdr;
	struct pmic_glink *pg = dev_get_drvdata(&rpdev->dev);
	unsigned long flags;

	if (len < sizeof(*hdr)) {
		dev_warn(pg->dev, "ignoring truncated message\n");
		return 0;
	}

	hdr = data;

	spin_lock_irqsave(&pg->client_lock, flags);
	list_for_each_entry(client, &pg->clients, node) {
		if (client->id == le32_to_cpu(hdr->owner))
			client->cb(data, len, client->priv);
	}
	spin_unlock_irqrestore(&pg->client_lock, flags);

	return 0;
}

static void pmic_glink_aux_release(struct device *dev)
{
	of_node_put(dev->of_node);
}

static int pmic_glink_add_aux_device(struct pmic_glink *pg,
				     struct auxiliary_device *aux,
				     const char *name)
{
	struct device *parent = pg->dev;
	struct device_node *node = NULL;
	int ret;

	aux->name = name;
	aux->dev.parent = parent;
	aux->dev.release = pmic_glink_aux_release;
	if (!strcmp(name, "ucsi"))
		node = of_get_compatible_child(parent->of_node, "qcom,ucsi-glink");
	aux->dev.of_node = node ? node : of_node_get(parent->of_node);
	dev_info(parent, "7.3dbg: auxiliary add begin channel=%s name=%s node=%pOF\n",
		 pg->channel_name, name, aux->dev.of_node);
	ret = auxiliary_device_init(aux);
	if (ret) {
		dev_err(parent,
			"7.3dbg: auxiliary init failed channel=%s name=%s ret=%d\n",
			pg->channel_name, name, ret);
		of_node_put(aux->dev.of_node);
		return ret;
	}

	ret = auxiliary_device_add(aux);
	if (ret) {
		dev_err(parent,
			"7.3dbg: auxiliary add failed channel=%s name=%s id=%d ret=%d\n",
			pg->channel_name, name, aux->id, ret);
		auxiliary_device_uninit(aux);
	} else {
		dev_info(parent,
			 "7.3dbg: auxiliary add complete channel=%s name=%s id=%d\n",
			 pg->channel_name, name, aux->id);
	}

	return ret;
}

static void pmic_glink_del_aux_device(struct pmic_glink *pg,
				      struct auxiliary_device *aux)
{
	auxiliary_device_delete(aux);
	auxiliary_device_uninit(aux);
}

static void pmic_glink_state_notify_clients(struct pmic_glink *pg)
{
	struct pmic_glink_client *client;
	unsigned int new_state = pg->client_state;
	unsigned long flags;

	if (pg->client_state != SERVREG_SERVICE_STATE_UP) {
		if (pg->pdr_state == SERVREG_SERVICE_STATE_UP && pg->ept)
			new_state = SERVREG_SERVICE_STATE_UP;
	} else {
		if (pg->pdr_state == SERVREG_SERVICE_STATE_DOWN || !pg->ept)
			new_state = SERVREG_SERVICE_STATE_DOWN;
	}

	if (new_state != pg->client_state) {
		spin_lock_irqsave(&pg->client_lock, flags);
		list_for_each_entry(client, &pg->clients, node)
			client->pdr_notify(client->priv, new_state);
		spin_unlock_irqrestore(&pg->client_lock, flags);
		pg->client_state = new_state;
	}
}

static void pmic_glink_pdr_callback(int state, char *svc_path, void *priv)
{
	struct pmic_glink *pg = priv;

	guard(mutex)(&pg->state_lock);
	pg->pdr_state = state;

	pmic_glink_state_notify_clients(pg);
}

static int pmic_glink_rpmsg_probe(struct rpmsg_device *rpdev)
{
	struct pmic_glink *pg = NULL;
	struct pmic_glink *candidate;

	mutex_lock(&__pmic_glink_lock);
	list_for_each_entry(candidate, &pmic_glink_devices, node) {
		if (!strcmp(candidate->channel_name, rpdev->id.name)) {
			pg = candidate;
			break;
		}
	}
	if (!pg) {
		mutex_unlock(&__pmic_glink_lock);
		return dev_err_probe(&rpdev->dev, -EPROBE_DEFER,
				     "no PMIC GLINK transport for %s\n", rpdev->id.name);
	}

	dev_set_drvdata(&rpdev->dev, pg);
	pg->pdr_available = rpdev->id.driver_data;
	mutex_unlock(&__pmic_glink_lock);

	guard(mutex)(&pg->state_lock);
	pg->ept = rpdev->ept;
	if (!pg->pdr_available)
		pg->pdr_state = SERVREG_SERVICE_STATE_UP;
	pmic_glink_state_notify_clients(pg);
	dev_info(pg->dev, "PMIC GLINK endpoint attached channel=%s pdr=%u\n",
		 pg->channel_name, pg->pdr_available);

	return 0;
}

static void pmic_glink_rpmsg_remove(struct rpmsg_device *rpdev)
{
	struct pmic_glink *pg = dev_get_drvdata(&rpdev->dev);

	if (!pg)
		return;

	dev_set_drvdata(&rpdev->dev, NULL);
	guard(mutex)(&pg->state_lock);
	pg->ept = NULL;
	if (!pg->pdr_available)
		pg->pdr_state = SERVREG_SERVICE_STATE_DOWN;
	pmic_glink_state_notify_clients(pg);
}

static const struct rpmsg_device_id pmic_glink_rpmsg_id_match[] = {
	{.name = "PMIC_RTR_ADSP_APPS", .driver_data = true },
	{.name = "PMIC_RTR_SOCCP_APPS", .driver_data = false },
	{}
};

static struct rpmsg_driver pmic_glink_rpmsg_driver = {
	.probe = pmic_glink_rpmsg_probe,
	.remove = pmic_glink_rpmsg_remove,
	.callback = pmic_glink_rpmsg_callback,
	.id_table = pmic_glink_rpmsg_id_match,
	.drv  = {
		.name  = "qcom_pmic_glink_rpmsg",
	},
};

static int pmic_glink_probe(struct platform_device *pdev)
{
	struct device_node *charger_node __free(device_node) = NULL;
	struct pdr_service *service;
	struct pmic_glink *pg;
	const char *channel_name;
	int ret;

	pg = devm_kzalloc(&pdev->dev, sizeof(*pg), GFP_KERNEL);
	if (!pg)
		return -ENOMEM;

	dev_set_drvdata(&pdev->dev, pg);

	pg->dev = &pdev->dev;

	INIT_LIST_HEAD(&pg->node);
	INIT_LIST_HEAD(&pg->clients);
	spin_lock_init(&pg->client_lock);
	mutex_init(&pg->state_lock);

	pg->data = of_device_get_match_data(&pdev->dev);
	if (!pg->data)
		return -EINVAL;

	channel_name = pg->data->channel_name ?: PMIC_GLINK_PRIMARY_CHANNEL;
	ret = of_property_read_string(pdev->dev.of_node,
				      "qcom,pmic-glink-channel", &channel_name);
	if (ret && ret != -EINVAL)
		return dev_err_probe(&pdev->dev, ret,
				     "failed to read PMIC GLINK channel\n");
	if (strcmp(channel_name, PMIC_GLINK_PRIMARY_CHANNEL) &&
	    strcmp(channel_name, PMIC_GLINK_SOCCP_CHANNEL) &&
	    strcmp(channel_name, PMIC_GLINK_LOG_CHANNEL))
		return dev_err_probe(&pdev->dev, -EINVAL,
				     "unsupported PMIC GLINK channel %s\n", channel_name);

	pg->channel_name = channel_name;
	pg->client_mask = pg->data->client_mask;
	if (!strcmp(pg->channel_name, PMIC_GLINK_LOG_CHANNEL))
		pg->client_mask = 0;
	charger_node = of_get_child_by_name(pdev->dev.of_node, "qcom,battery_charger");
	if (of_device_is_available(charger_node))
		pg->client_mask &= ~BIT(PMIC_GLINK_CLIENT_BATT);
	dev_info(&pdev->dev, "7.3dbg: probe channel=%s clients=%lx charger_node=%pOF\n",
		 pg->channel_name, pg->client_mask, charger_node);

	if (strcmp(pg->channel_name, PMIC_GLINK_LOG_CHANNEL)) {
		pg->pdr = pdr_handle_alloc(pmic_glink_pdr_callback, pg);
		if (IS_ERR(pg->pdr)) {
			ret = dev_err_probe(&pdev->dev, PTR_ERR(pg->pdr),
					    "failed to initialize pdr\n");
			return ret;
		}
	} else {
		pg->pdr_state = SERVREG_SERVICE_STATE_UP;
	}

	if (pg->client_mask & BIT(PMIC_GLINK_CLIENT_UCSI)) {
		ret = pmic_glink_add_aux_device(pg, &pg->ucsi_aux, "ucsi");
		if (ret)
			goto out_release_pdr_handle;
	}
	if (pg->client_mask & BIT(PMIC_GLINK_CLIENT_ALTMODE)) {
		ret = pmic_glink_add_aux_device(pg, &pg->altmode_aux, "altmode");
		if (ret)
			goto out_release_ucsi_aux;
	}
	if (pg->client_mask & BIT(PMIC_GLINK_CLIENT_BATT)) {
		ret = pmic_glink_add_aux_device(pg, &pg->ps_aux, "power-supply");
		if (ret)
			goto out_release_altmode_aux;
	}

	if (pg->pdr && pg->data->charger_pdr_service_name &&
	    pg->data->charger_pdr_service_path) {
		service = pdr_add_lookup(pg->pdr, pg->data->charger_pdr_service_name,
					 pg->data->charger_pdr_service_path);
		if (IS_ERR(service)) {
			ret = dev_err_probe(&pdev->dev, PTR_ERR(service),
					    "failed adding pdr lookup for charger_pd\n");
			goto out_release_aux_devices;
		}
	}

	if (of_device_is_available(charger_node)) {
		pg->battery_pdev = of_platform_device_create(charger_node, NULL, &pdev->dev);
		if (!pg->battery_pdev) {
			ret = -ENODEV;
			goto out_release_aux_devices;
		}
		dev_info(pg->dev, "7.3dbg: created battery_charger platform device %s\n",
			 dev_name(&pg->battery_pdev->dev));
	}

	mutex_lock(&__pmic_glink_lock);
	list_add_tail(&pg->node, &pmic_glink_devices);
	mutex_unlock(&__pmic_glink_lock);
	dev_info(pg->dev, "PMIC GLINK transport ready channel=%s clients=%lx\n",
		 pg->channel_name, pg->client_mask);

	return 0;

out_release_aux_devices:
	if (pg->client_mask & BIT(PMIC_GLINK_CLIENT_BATT))
		pmic_glink_del_aux_device(pg, &pg->ps_aux);
out_release_altmode_aux:
	if (pg->client_mask & BIT(PMIC_GLINK_CLIENT_ALTMODE))
		pmic_glink_del_aux_device(pg, &pg->altmode_aux);
out_release_ucsi_aux:
	if (pg->client_mask & BIT(PMIC_GLINK_CLIENT_UCSI))
		pmic_glink_del_aux_device(pg, &pg->ucsi_aux);
out_release_pdr_handle:
	if (pg->pdr)
		pdr_handle_release(pg->pdr);

	return ret;
}

static void pmic_glink_remove(struct platform_device *pdev)
{
	struct pmic_glink *pg = dev_get_drvdata(&pdev->dev);

	if (pg->battery_pdev)
		of_platform_device_destroy(&pg->battery_pdev->dev, NULL);

	mutex_lock(&__pmic_glink_lock);
	if (!list_empty(&pg->node))
		list_del_init(&pg->node);
	mutex_unlock(&__pmic_glink_lock);

	if (pg->pdr)
		pdr_handle_release(pg->pdr);

	if (pg->client_mask & BIT(PMIC_GLINK_CLIENT_BATT))
		pmic_glink_del_aux_device(pg, &pg->ps_aux);
	if (pg->client_mask & BIT(PMIC_GLINK_CLIENT_ALTMODE))
		pmic_glink_del_aux_device(pg, &pg->altmode_aux);
	if (pg->client_mask & BIT(PMIC_GLINK_CLIENT_UCSI))
		pmic_glink_del_aux_device(pg, &pg->ucsi_aux);
}

static const struct pmic_glink_data pmic_glink_adsp_data = {
	.client_mask = BIT(PMIC_GLINK_CLIENT_BATT) |
		       BIT(PMIC_GLINK_CLIENT_ALTMODE) |
		       BIT(PMIC_GLINK_CLIENT_UCSI),
	.channel_name = PMIC_GLINK_PRIMARY_CHANNEL,
	.charger_pdr_service_name = "tms/servreg",
	.charger_pdr_service_path = "msm/adsp/charger_pd",
};

static const struct pmic_glink_data pmic_glink_soccp_data = {
	.client_mask = BIT(PMIC_GLINK_CLIENT_BATT) |
		       BIT(PMIC_GLINK_CLIENT_ALTMODE) |
		       BIT(PMIC_GLINK_CLIENT_UCSI),
	.channel_name = PMIC_GLINK_SOCCP_CHANNEL,
};

static const struct of_device_id pmic_glink_of_match[] = {
	{ .compatible = "qcom,glymur-pmic-glink", .data = &pmic_glink_soccp_data },
	{ .compatible = "qcom,kaanapali-pmic-glink", .data = &pmic_glink_soccp_data },
	{ .compatible = "qcom,pmic-glink", .data = &pmic_glink_adsp_data },
	{}
};
MODULE_DEVICE_TABLE(of, pmic_glink_of_match);

static struct platform_driver pmic_glink_driver = {
	.probe = pmic_glink_probe,
	.remove = pmic_glink_remove,
	.driver = {
		.name = "qcom_pmic_glink",
		.of_match_table = pmic_glink_of_match,
	},
};

static int pmic_glink_init(void)
{
	int ret;

	ret = platform_driver_register(&pmic_glink_driver);
	if (ret < 0)
		return ret;

	ret = register_rpmsg_driver(&pmic_glink_rpmsg_driver);
	if (ret < 0) {
		platform_driver_unregister(&pmic_glink_driver);
		return ret;
	}

	return 0;
}
module_init(pmic_glink_init);

static void pmic_glink_exit(void)
{
	unregister_rpmsg_driver(&pmic_glink_rpmsg_driver);
	platform_driver_unregister(&pmic_glink_driver);
}
module_exit(pmic_glink_exit);

MODULE_DESCRIPTION("Qualcomm PMIC GLINK driver");
MODULE_LICENSE("GPL");
